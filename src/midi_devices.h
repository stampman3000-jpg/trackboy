#ifndef TRACKERBOY_MIDI_DEVICES_H
#define TRACKERBOY_MIDI_DEVICES_H

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>

#define TB_DEVICE_LIMIT 24

typedef struct {
    uint64_t id;                   /* immutable after publication */
    atomic_uint address;          /* 0 = offline, otherwise 1 + client * 256 + port */
    char name[96];                 /* protected by the catalog mutex */
} TbDevice;

typedef struct {
    TbDevice entry[TB_DEVICE_LIMIT];
    atomic_uint count;
    pthread_mutex_t lock;
    pthread_t thread;
    atomic_int running;
    int threaded;
    char path[512];
} TbDevices;

void tb_devices_init(TbDevices *devices);
void tb_devices_close(TbDevices *devices);
void tb_devices_scan(TbDevices *devices, FILE *file);
int tb_devices_index(TbDevices *devices, uint64_t id);
uint64_t tb_devices_id(TbDevices *devices, int index);
unsigned tb_devices_address(TbDevices *devices, uint64_t id);
void tb_devices_name(TbDevices *devices, uint64_t id, char *out, int size);

#endif
