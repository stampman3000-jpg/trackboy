#include "port_identity.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)
static FILE *listing(void) {
    FILE *f = tmpfile(); CHECK(f);
    fputs("Client 130 : \"TrackerBoy 1234abcd\" [User Legacy]\n"
          "Client 131 : \"TrackerBoy 1234abce\" [User Legacy]\n"
          "Client 132 : \"TrackerBoy 1234abcf Extra\" [User Legacy]\n"
          "Client 133 : \"TrackerBoy Grid\" [User Legacy]\n", f);
    rewind(f); return f;
}
int main(void) {
    FILE *f = listing(); CHECK(tb_port_identity(f, 0x1234abcd, -1) == 0x1234abcf); fclose(f);
    f = listing(); CHECK(tb_port_identity(f, 0x1234abce, 131) == 0x1234abce); fclose(f);
    f = listing(); CHECK(tb_port_identity(f, 0x1234abce, 130) == 0x1234abcf); fclose(f);
    f = listing(); CHECK(tb_port_identity(f, 0x98765432, -1) == 0x98765432); fclose(f);
    f = tmpfile(); CHECK(f);
    fputs("Client 130 : \"TrackerBoy ffffffff\" [User Legacy]\n", f); rewind(f);
    CHECK(tb_port_identity(f, UINT32_MAX, -1) == 1); fclose(f);
    CHECK(tb_port_identity(NULL, 0x12345678, -1) == 0x12345678);
    puts("MIDI port identity tests passed");
    return 0;
}
