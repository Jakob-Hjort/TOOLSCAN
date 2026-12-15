#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define REGISTRATION_CAPACITY 12
#define REGISTRATION_VERSION 1
typedef struct {
    char id[37];
    int32_t model_id;
    char address[18];
    char address_type[8];
    bool rejected;
} registration_t;
typedef struct {
    uint32_t version;
    uint32_t count;
    registration_t items[REGISTRATION_CAPACITY];
} registration_queue_t;
void registration_queue_init(registration_queue_t *queue);
bool registration_queue_valid(const registration_queue_t *queue);
int registration_find_id(const registration_queue_t *queue, const char *id);
int registration_find_device(const registration_queue_t *queue, int model_id,
                             const char *address, const char *type);
bool registration_push(registration_queue_t *queue, const registration_t *item);
bool registration_remove_ack(registration_queue_t *queue, const char *id, const char *status);
