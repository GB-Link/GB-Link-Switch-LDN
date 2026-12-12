/**
 * The 3DS key the ESP32 board needs (AES key slot 0x2D's normal key, which seals the 3DS's local wireless), from the keys the
 * Azahar emulator is built with:
 *  - fetched from Azahar's source on GitHub (src/core/hw/default_keys.h, 60 KB);
 *  - or found in a file the player has: Azahar's program (azahar.exe, the AppImage, Contents/MacOS/azahar in Azahar.app, the
 *    libretro core, Android's libcitra-android.so), a download from Azahar's releases page that holds one (the .zip files and
 *    the .apk; not the installers, whose compression a browser cannot undo), a keys file with a slot0x2DKeyN line (Azahar's
 *    sysdata/keys.txt, Citra's sysdata/aes_keys.txt), or default_keys.h itself.
 * A file is read in this page only. Nothing of it is kept or sent anywhere but the key, to the board.
 */

const KEY_LINE = /^\s*slot0x2DKeyN\s*=\s*([0-9a-fA-F]{32})\s*$/im;
// Azahar's built-in keys are a text encrypted with AES-128-CBC under an all-zero key and IV (GetBuiltInKeys in
// src/core/hw/aes/key.cpp). The text starts with this line, so its first 16 bytes, encrypted, mark where it is in the program.
const BLOB_START = '# Default keys f';
const TEXT_LIMIT = 4 * 1024 * 1024;
const CHUNK = 8 * 1024 * 1024;
const BLOB_READ = 64 * 1024;
const ZERO = new Uint8Array(16);
// default_keys.h of the 2127.1 release, from GitHub and from jsDelivr's copy of GitHub; both let any page fetch it
const KEY_SOURCE_URLS = [
    'https://raw.githubusercontent.com/azahar-emu/azahar/2127.1/src/core/hw/default_keys.h',
    'https://cdn.jsdelivr.net/gh/azahar-emu/azahar@2127.1/src/core/hw/default_keys.h',
];
// The programs that carry the keys, by file name
const PROGRAM_NAME = /^(azahar(\.exe)?|azahar_libretro\.\w+|libcitra-android\.so|azahar[\w.-]*\.appimage)$/i;
const ZIP_LOCAL = 0x04034b50;
const ZIP_CENTRAL = 0x02014b50;
const ZIP_END = 0x06054b50;

/** Resolves with the key as 32 hex digits, or null when the file has none this page can find. */
export async function find3dsKey(file) {
    if (file.size <= TEXT_LIMIT) {
        const text = latin1(new Uint8Array(await file.arrayBuffer()));
        const line = text.match(KEY_LINE);
        if (line) return line[1];
        const source = text.indexOf('default_keys_enc[]');
        if (source >= 0) {
            const body = text.slice(text.indexOf('{', source) + 1, text.indexOf('}', source));
            const blob = Uint8Array.from(body.match(/0x[0-9a-fA-F]{2}/g) ?? [], (hex) => parseInt(hex, 16));
            if (blob.length >= 16) return keyIn(await decrypt(blob));
        }
    }
    if (await isZip(file)) return findInZip(file);
    return findInProgram(file);
}

/** Fetches Azahar's default_keys.h and resolves with the key, or null when no address answered with it. */
export async function fetch3dsKey() {
    for (const url of KEY_SOURCE_URLS) {
        try {
            const response = await fetch(url, { referrerPolicy: 'no-referrer', signal: AbortSignal.timeout(20000) });
            const key = response.ok ? await find3dsKey(await response.blob()) : null;
            if (key) return key;
        } catch {
            // the next address
        }
    }
    return null;
}

/**
 * The files to look in from a drop: the files themselves, and for a dropped folder (Azahar.app, which is a folder on macOS, an
 * unpacked download or the folder Azahar is installed in) the programs in it.
 */
export async function keyFilesFromDrop(dataTransfer) {
    // The drop's items can be read only while its event runs: everything is taken from them before the first wait.
    const items = Array.from(dataTransfer?.items ?? []).map((item) => ({ entry: item.webkitGetAsEntry?.() ?? null, file: item.getAsFile?.() ?? null }));
    const dropped = Array.from(dataTransfer?.files ?? []);
    const files = [];
    for (const { entry, file } of items) {
        if (entry?.isDirectory) files.push(...(await folderPrograms(entry)));
        else if (file) files.push(file);
    }
    return files.length ? files : dropped;
}

async function findInProgram(file) {
    const key = await zeroKey();
    const marker = (await encrypt(key, new TextEncoder().encode(BLOB_START))).subarray(0, 16);
    for (let start = 0; start < file.size; start += CHUNK - 15) {
        const bytes = new Uint8Array(await file.slice(start, Math.min(file.size, start + CHUNK)).arrayBuffer());
        for (let at = bytes.indexOf(marker[0]); at >= 0 && at + 16 <= bytes.length; at = bytes.indexOf(marker[0], at + 1)) {
            let match = true;
            for (let i = 1; i < 16 && match; i++) match = bytes[at + i] === marker[i];
            if (!match) continue;
            const blob = new Uint8Array(await file.slice(start + at, Math.min(file.size, start + at + BLOB_READ)).arrayBuffer());
            const found = keyIn(await decrypt(blob, key));
            if (found) return found;
        }
        if (start + CHUNK >= file.size) break;
    }
    return null;
}

async function isZip(file) {
    const head = await file.slice(0, 4).arrayBuffer();
    return head.byteLength === 4 && new DataView(head).getUint32(0, true) === ZIP_LOCAL;
}

// The programs in a .zip or .apk, unpacked with the browser's own deflate
async function findInZip(file) {
    for (const entry of await zipDirectory(file)) {
        if (!PROGRAM_NAME.test(entry.name.split(/[/\\]/).pop())) continue;
        const program = await zipEntry(file, entry);
        const key = program && (await findInProgram(program));
        if (key) return key;
    }
    return null;
}

async function zipDirectory(file) {
    // The end record closes the file, after a comment of up to 64 KB. A ZIP64 archive's offsets do not fit it and it is not read.
    const tail = new DataView(await file.slice(Math.max(0, file.size - 22 - 0xFFFF)).arrayBuffer());
    let end = tail.byteLength - 22;
    while (end >= 0 && tail.getUint32(end, true) !== ZIP_END) end--;
    if (end < 0) return [];
    const size = tail.getUint32(end + 12, true);
    const offset = tail.getUint32(end + 16, true);
    if (offset + size > file.size) return [];
    const directory = new DataView(await file.slice(offset, offset + size).arrayBuffer());
    const names = new TextDecoder();
    const entries = [];
    for (let at = 0; at + 46 <= directory.byteLength && directory.getUint32(at, true) === ZIP_CENTRAL;) {
        const nameLength = directory.getUint16(at + 28, true);
        entries.push({
            method: directory.getUint16(at + 10, true),
            size: directory.getUint32(at + 20, true),
            offset: directory.getUint32(at + 42, true),
            name: names.decode(new Uint8Array(directory.buffer, at + 46, nameLength)),
        });
        at += 46 + nameLength + directory.getUint16(at + 30, true) + directory.getUint16(at + 32, true);
    }
    return entries;
}

async function zipEntry(file, entry) {
    const header = new DataView(await file.slice(entry.offset, entry.offset + 30).arrayBuffer());
    if (header.byteLength < 30 || header.getUint32(0, true) !== ZIP_LOCAL) return null;
    const start = entry.offset + 30 + header.getUint16(26, true) + header.getUint16(28, true);
    const data = file.slice(start, start + entry.size);
    if (entry.method === 0) return data;
    if (entry.method !== 8) return null;
    return new Response(data.stream().pipeThrough(new DecompressionStream('deflate-raw'))).blob();
}

function keyIn(bytes) {
    return latin1(bytes).match(KEY_LINE)?.[1] ?? null;
}

function latin1(bytes) {
    let text = '';
    for (let i = 0; i < bytes.length; i += 0x8000) text += String.fromCharCode(...bytes.subarray(i, i + 0x8000));
    return text;
}

function zeroKey() {
    return crypto.subtle.importKey('raw', ZERO, 'AES-CBC', false, ['encrypt', 'decrypt']);
}

async function encrypt(key, bytes, iv = ZERO) {
    return new Uint8Array(await crypto.subtle.encrypt({ name: 'AES-CBC', iv }, key, bytes));
}

// CBC without padding: the browser's decryption wants PKCS#7 padding at the end, so a block that decrypts to a full block of
// padding is added after the last one (its encryption chained on the last block).
async function decrypt(blob, key = null) {
    key ??= await zeroKey();
    const data = blob.subarray(0, blob.length - (blob.length % 16));
    if (!data.length) return new Uint8Array(0);
    const padding = await encrypt(key, new Uint8Array(0), data.subarray(data.length - 16));
    const joined = new Uint8Array(data.length + 16);
    joined.set(data);
    joined.set(padding.subarray(0, 16), data.length);
    return new Uint8Array(await crypto.subtle.decrypt({ name: 'AES-CBC', iv: ZERO }, key, joined));
}

// Four levels reach the program in an unpacked macOS download: azahar-macos-…/Azahar.app/Contents/MacOS/azahar
async function folderPrograms(folder, depth = 4) {
    const programs = [];
    for (const entry of await folderEntries(folder)) {
        if (entry.isFile && PROGRAM_NAME.test(entry.name)) programs.push(await new Promise((resolve, reject) => entry.file(resolve, reject)));
        else if (entry.isDirectory && depth > 1) programs.push(...(await folderPrograms(entry, depth - 1)));
    }
    return programs;
}

function folderEntries(folder) {
    return new Promise((resolve) => {
        const reader = folder.createReader();
        const all = [];
        const next = () => reader.readEntries((batch) => {
            if (!batch.length) resolve(all);
            else { all.push(...batch); next(); }
        }, () => resolve(all));
        next();
    });
}
