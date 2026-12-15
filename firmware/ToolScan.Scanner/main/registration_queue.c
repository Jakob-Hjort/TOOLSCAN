#include "registration_queue.h"
#include <string.h>
#include <ctype.h>

static bool valid_item(const registration_t *item)
{
    if (item->model_id <= 0 || item->id[36] != '\0' || item->address[17] != '\0' ||
        memchr(item->address_type, 0, sizeof(item->address_type)) == NULL) { return false; }
    for (unsigned i = 0; i < 36; ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (item->id[i] != '-') { return false; }
        } else if (!isxdigit((unsigned char)item->id[i])) { return false; }
    }
    for (unsigned i = 0; i < 17; ++i) {
        if (i % 3 == 2) { if (item->address[i] != ':') { return false; } }
        else if (!isxdigit((unsigned char)item->address[i])) { return false; }
    }
    return strcmp(item->address_type, "public") == 0 || strcmp(item->address_type, "random") == 0;
}
void registration_queue_init(registration_queue_t *queue)
{
    memset(queue, 0, sizeof(*queue)); queue->version = REGISTRATION_VERSION;
}
bool registration_queue_valid(const registration_queue_t *queue)
{
    if (queue->version != REGISTRATION_VERSION || queue->count > REGISTRATION_CAPACITY) { return false; }
    for (unsigned i = 0; i < queue->count; ++i) {
        if (!valid_item(&queue->items[i])) { return false; }
        for (unsigned j = 0; j < i; ++j) {
            if (strcmp(queue->items[i].id, queue->items[j].id) == 0) { return false; }
        }
    }
    return true;
}
int registration_find_id(const registration_queue_t *queue, const char *id)
{
    for (unsigned i = 0; i < queue->count; ++i) {
        if (strcmp(queue->items[i].id, id) == 0) { return (int)i; }
    }
    return -1;
}
int registration_find_device(const registration_queue_t *queue, int model_id, const char *address, const char *type)
{
    for (unsigned i = 0; i < queue->count; ++i) {
        const registration_t *r = &queue->items[i];
        if (r->model_id == model_id && strcmp(r->address, address) == 0 && strcmp(r->address_type, type) == 0) { return (int)i; }
    }
    return -1;
}
bool registration_push(registration_queue_t *queue, const registration_t *item)
{
    if (!valid_item(item) || queue->count >= REGISTRATION_CAPACITY ||
        registration_find_id(queue, item->id) >= 0 ||
        registration_find_device(queue, item->model_id, item->address, item->address_type) >= 0) { return false; }
    queue->items[queue->count++] = *item; return true;
}
bool registration_remove_ack(registration_queue_t *queue, const char *id, const char *status)
{
    if (strcmp(status, "created") != 0 && strcmp(status, "already_registered") != 0) { return false; }
    int index = registration_find_id(queue, id);
    if (index < 0) { return false; }
    memmove(&queue->items[index], &queue->items[index + 1],
            (queue->count - (unsigned)index - 1) * sizeof(queue->items[0]));
    memset(&queue->items[--queue->count], 0, sizeof(queue->items[0]));
    return true;
}
