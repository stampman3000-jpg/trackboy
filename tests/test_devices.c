#define _POSIX_C_SOURCE 200809L
#include "midi_devices.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

int main(void) {
    CHECK(!setenv("TB_MIDI_DEVICES_TEST", "tests/fixtures/midi-devices.txt", 1));
    TbDevices d; tb_devices_init(&d);
    atomic_store(&d.running, 0);
    if (d.threaded) { pthread_join(d.thread, NULL); d.threaded = 0; }
    CHECK(atomic_load(&d.count) == 3);
    uint64_t mpc = tb_devices_id(&d, 1), um = tb_devices_id(&d, 2), digitone = tb_devices_id(&d, 3);
    CHECK(mpc && um && digitone && mpc != um && um != digitone);
    CHECK(tb_devices_address(&d, digitone) == 1u + 24u * 256u);
    char name[40]; tb_devices_name(&d, digitone, name, sizeof name);
    CHECK(!strcmp(name, "Elektron Digitone II"));

    FILE *f = tmpfile(); CHECK(f);
    fputs("Client 61 : \"Elektron Digitone II\" [Kernel Legacy]\n"
          "  Port 5 : \"Elektron Digitone II MIDI 1\" (RWeX) [In/Out]\n", f);
    rewind(f); tb_devices_scan(&d, f); fclose(f);
    CHECK(tb_devices_id(&d, 3) == digitone && tb_devices_address(&d, digitone) == 1u + 61u * 256u + 5u);
    CHECK(!tb_devices_address(&d, um));
    tb_devices_name(&d, um, name, sizeof name); CHECK(strstr(name, "OFF") != NULL);

    f = tmpfile(); CHECK(f);
    fputs("Client 61 : \"Elektron Digitone II\" [Kernel Legacy]\n"
          "  Port 5 : \"Elektron Digitone II MIDI 1\" (RWeX) [In/Out]\n"
          "Client 62 : \"Elektron Digitone II\" [Kernel Legacy]\n"
          "  Port 5 : \"Elektron Digitone II MIDI 1\" (RWeX) [In/Out]\n", f);
    rewind(f); tb_devices_scan(&d, f); fclose(f);
    CHECK(!tb_devices_address(&d, digitone)); /* identical names cannot be routed safely */
    tb_devices_close(&d);
    puts("MIDI device discovery tests passed");
    return 0;
}
