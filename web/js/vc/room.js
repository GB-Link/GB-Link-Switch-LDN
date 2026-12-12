// Two of the trade code's server connections (src/services/WebSocketClient.js) in one room in this page, as the trade server
// pairs two players (serving.py of PokemonGB_Online_Trades 5.1): what one sends reaches the other, and the requests the
// server answers itself get its answers here: its version, the random data, and in battles the reseed and the pick of Player 1.

const SEND = 0x53; // 'S'
const GET = 0x47;  // 'G'
const VERSION = [5, 0, 1, 0, 0, 0]; // 5.1.0, three 16-bit little-endian numbers
const RANDOM_BYTES = 10;
const RANDOM_HIGHEST = 0xFC;
// A trade's random data is the player's own, made again once it has not been asked for in this long
const RANDOM_KEPT_MS = 2 * 60 * 1000;
const YOU_ARE_P1 = 0x49;

const randomData = () => Array.from({ length: RANDOM_BYTES }, () => Math.floor(Math.random() * (RANDOM_HIGHEST + 1)));

class RoomSocket extends EventTarget {
    constructor(room, seat) {
        super();
        this.room = room;
        this.seat = seat;
        this.onopen = this.onclose = this.onerror = this.onmessage = null;
    }

    send(data) {
        this.room.receive(this.seat, data);
    }

    close() {
        this.room.close(this.seat);
    }
}

class Room {
    constructor(clients, gen, battle) {
        this.clients = clients;
        this.gen = gen;
        this.battle = battle;
        this.open = true;
        this.random = clients.map(() => ({ data: null, at: 0 }));
        this.shared = null; // a battle's random data, the same for both until a reseed
        this.p1 = null;     // the seat the room picked as Player 1
    }

    receive(seat, data) {
        if (!this.open || !(data instanceof Uint8Array) || data.length < 5) return;
        const packet = data.slice();
        const type = String.fromCharCode(...packet.subarray(1, 5));
        const answer = packet[0] === GET ? this.answer(seat, type) : null;
        if (answer) this.deliver(seat, type, answer);
        else if (packet[0] === SEND || packet[0] === GET) this.forward(1 - seat, packet);
    }

    answer(seat, type) {
        const gen = String(this.gen);
        if (type === `VES${gen}`) return VERSION;
        if (type === `RAN${gen}`) {
            if (this.battle) return (this.shared ??= randomData());
            const own = this.random[seat];
            if (!own.data || Date.now() - own.at > RANDOM_KEPT_MS) own.data = randomData();
            own.at = Date.now();
            return own.data;
        }
        if (!this.battle) return null;
        if (type === `RSS${gen}`) {
            this.shared = null;
            return [1];
        }
        if (type === `WP1${gen}`) {
            this.p1 ??= Math.random() < 0.5 ? 0 : 1;
            return [this.p1 === seat ? YOU_ARE_P1 : 0];
        }
        return null;
    }

    deliver(seat, type, data) {
        const packet = new Uint8Array(7 + data.length);
        packet[0] = SEND;
        for (let i = 0; i < 4; i++) packet[1 + i] = type.charCodeAt(i);
        packet[5] = (data.length >> 8) & 0xFF;
        packet[6] = data.length & 0xFF;
        packet.set(data, 7);
        this.forward(seat, packet);
    }

    // As over a network, after the sender's own code has run on
    forward(seat, packet) {
        queueMicrotask(() => {
            const client = this.clients[seat];
            if (!this.open || !client.isConnected) return;
            client.ws.dispatchEvent(new MessageEvent('message', { data: packet.buffer }));
            client.processReceivedData(packet);
        });
    }

    // One player leaving closes the room, and the other's connection with it
    close(seat) {
        if (!this.open) return;
        this.open = false;
        const other = this.clients[1 - seat];
        if (!other.isConnected) return;
        other.isConnected = false;
        other.onDisconnect?.({ code: 1000, reason: 'the other player left' });
    }
}

/** Two connected WebSocketClients in one room, for Gen `gen` (1 or 2) trades or battles. */
export function joinRoom(WebSocketClient, gen, battle) {
    const clients = [new WebSocketClient(), new WebSocketClient()];
    const room = new Room(clients, gen, battle);
    clients.forEach((client, seat) => {
        client.ws = new RoomSocket(room, seat);
        client.url = 'this page';
        client.isConnected = true;
    });
    return clients;
}
