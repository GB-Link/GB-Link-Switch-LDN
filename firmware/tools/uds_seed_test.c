/* Host test of the session's battle seed (uds-session.c): a host's session and a joiner's talk to each other over lossless
   pipes; once the host's Start unit (EF) has crossed, both sides have the same seed, and it is the host's unitValue as a 3DS
   reads it off a unit (little-endian at offset 28). Build and run from the firmware directory:

       G=components/vc_adapter; cc -std=gnu17 -Wall -I tools/host_stubs -I $G -I $G/gbwrap/include tools/uds_seed_test.c \
          $G/gbwrap/uds-session.c $G/gbwrap/uds-pia.c -lcrypto -o build/host-tests/uds_seed_test && build/host-tests/uds_seed_test */
#include <stdio.h>
#include <string.h>

#include <mgba/internal/gb/sio/uds-session.h>

#define QUEUE 64
struct pipe {
	uint8_t frame[QUEUE][UDS_MAX_FRAME_SIZE];
	size_t size[QUEUE];
	int head, count;
};
static struct pipe toJoiner, toHost;

static void put(void* context, const uint8_t* frame, size_t size) {
	struct pipe* pipe = context;
	if (pipe->count == QUEUE) {
		return;
	}
	int slot = (pipe->head + pipe->count++) % QUEUE;
	memcpy(pipe->frame[slot], frame, size);
	pipe->size[slot] = size;
}

static void deliver(struct pipe* pipe, struct UDSSession* to, uint32_t now) {
	while (pipe->count) {
		int slot = pipe->head;
		pipe->head = (pipe->head + 1) % QUEUE;
		--pipe->count;
		udsSessionReceive(to, now, pipe->frame[slot], pipe->size[slot]);
	}
}

static int failures;
#define CHECK(what, ok) do { printf("%s %s\n", (ok) ? "PASS" : "FAIL", what); if (!(ok)) ++failures; } while (0)

static struct UDSSession host, joiner;

int main(void) {
	const uint32_t unitValue = 0x12345679;
	struct UDSSessionConfig config;
	memset(&config, 0, sizeof(config));
	config.host = true;
	config.connectionId = 0x42;
	config.tickBase = 0x25C3B5D2F0ULL;
	config.sequenceBase = (uint32_t) config.tickBase;
	config.profileRole = 0x01;
	config.unitValue = unitValue;
	udsSessionInit(&host, &config, put, &toJoiner);

	memset(&config, 0, sizeof(config));
	config.connectionId = 0x57;
	config.tickBase = 0x25C3B5D2F0ULL + 0x10000;
	config.sequenceBase = (uint32_t) config.tickBase;
	config.profileRole = 0x06;
	config.gameRoleFlags[0] = 0x01;
	config.gameRoleFlags[1] = 0x01;
	udsSessionInit(&joiner, &config, put, &toHost);

	uint32_t seed = 0;
	CHECK("a joiner has no seed before the host's Start unit", !udsSessionSeed(&joiner, &seed));
	CHECK("a host has its seed from the start", udsSessionSeed(&host, &seed) && seed == 0x79563412);

	udsSessionStart(&host, 0);
	udsSessionStart(&joiner, 0);
	bool started = false;
	uint8_t unit = 0;
	bool got = false;
	uint32_t now;
	for (now = 1; now < 5000 && !got; ++now) {
		deliver(&toJoiner, &joiner, now);
		deliver(&toHost, &host, now);
		udsSessionPoll(&host, now);
		udsSessionPoll(&joiner, now);
		if (!started && udsSessionReadyToStart(&host)) {
			started = udsSessionQueueUnit(&host, 0xEF);
			udsSessionFlush(&host, now);
			CHECK("the joiner is not seeded by the setup alone", !udsSessionSeed(&joiner, &seed));
		}
		got = udsSessionPopUnit(&joiner, &unit);
	}
	CHECK("the host's Start unit reached the joiner", started && got && unit == 0xEF);
	seed = 0;
	CHECK("the joiner's seed is the host's, read little-endian off the unit", udsSessionSeed(&joiner, &seed) && seed == 0x79563412);

	uint8_t payload[36];
	struct UDSUnit start = { .index = UDS_FIRST_INDEX, .ack = UDS_FIRST_INDEX, .byte = 0xEF, .roleFlags = { 0xFE }, .value = unitValue };
	udsUnitEncode(payload, &start);
	CHECK("the seed on the wire: 12 34 56 79 at offset 28", payload[28] == 0x12 && payload[29] == 0x34 && payload[30] == 0x56 && payload[31] == 0x79);

	printf(failures ? "%d FAILED\n" : "ALL PASS\n", failures);
	return failures != 0;
}
