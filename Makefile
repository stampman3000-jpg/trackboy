CC ?= cc
CFLAGS ?= -std=c11 -O1 -g -Wall -Wextra -Werror

.PHONY: test host-test clean
test: build/test_tracker build/test_devices build/test_mpc_ext build/test_native_keys build/test_port_identity build/test_view_state
	./build/test_tracker
	./build/test_devices
	./build/test_mpc_ext
	./build/test_native_keys
	./build/test_port_identity
	./build/test_view_state

build/test_tracker: src/tracker.c src/state.c src/tb_ext_noop.c src/tb_ext.h src/tracker.h tests/test_tracker.c
	mkdir -p build
	$(CC) $(CFLAGS) -Isrc src/tracker.c src/state.c src/tb_ext_noop.c tests/test_tracker.c -lm -o $@

build/test_devices: src/midi_devices.c src/midi_devices.h tests/test_devices.c tests/fixtures/midi-devices.txt
	mkdir -p build
	$(CC) $(CFLAGS) -DTB_TEST -Isrc src/midi_devices.c tests/test_devices.c -pthread -o $@

build/test_mpc_ext: src/mpc_ext_client.c src/mpc_ext_client.h tests/test_mpc_ext.c
	mkdir -p build
	$(CC) $(CFLAGS) -DTB_TEST -Isrc src/mpc_ext_client.c tests/test_mpc_ext.c -lm -pthread -o $@

build/test_native_keys: src/native_keys.c src/native_keys.h src/remote_keys.h src/mpc_ext_client.h tests/test_native_keys.c
	mkdir -p build
	$(CC) $(CFLAGS) -DTB_TEST -Isrc src/native_keys.c tests/test_native_keys.c -pthread -o $@

build/test_port_identity: src/port_identity.c src/port_identity.h tests/test_port_identity.c
	mkdir -p build
	$(CC) $(CFLAGS) -Isrc src/port_identity.c tests/test_port_identity.c -o $@

build/test_view_state: src/view_state.c src/view_state.h tests/test_view_state.c
	mkdir -p build
	$(CC) $(CFLAGS) -Isrc src/view_state.c tests/test_view_state.c -o $@

host-test:
	./tests/host-test.sh

clean:
	rm -rf build mpc/build
