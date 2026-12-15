#include "registration_queue.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); exit(1); } } while (0)
static registration_t item(unsigned index)
{
    registration_t r = {0};
    snprintf(r.id, sizeof(r.id), "e7151ec8-0abd-4f20-938f-%012u", index);
    snprintf(r.address, sizeof(r.address), "AA:BB:CC:DD:EE:%02X", index);
    r.model_id = 27; memcpy(r.address_type, "random", 7); return r;
}
int main(void)
{
    registration_queue_t queue;
    registration_queue_init(&queue);
    CHECK(registration_queue_valid(&queue));
    for (unsigned i = 0; i < REGISTRATION_CAPACITY; ++i) {
        registration_t r = item(i); CHECK(registration_push(&queue, &r));
        CHECK(!registration_push(&queue, &r));
    }
    registration_t extra = item(20);
    CHECK(!registration_push(&queue, &extra));
    CHECK(queue.count == REGISTRATION_CAPACITY);
    /* A broker PUBACK, a rejection, and an unrelated app ACK cannot lose data. */
    registration_queue_t before = queue;
    CHECK(!registration_remove_ack(&queue, queue.items[0].id, "published"));
    CHECK(!registration_remove_ack(&queue, queue.items[0].id, "error"));
    CHECK(!registration_remove_ack(&queue, extra.id, "created"));
    CHECK(memcmp(&before, &queue, sizeof(queue)) == 0);
    /* Simulate reboot by reading a byte-for-byte NVS blob. ID/rejection survives. */
    queue.items[1].rejected = true;
    unsigned char flash[sizeof(queue)]; memcpy(flash, &queue, sizeof(queue));
    registration_queue_t rebooted; memcpy(&rebooted, flash, sizeof(rebooted));
    CHECK(registration_queue_valid(&rebooted));
    CHECK(rebooted.items[1].rejected);
    CHECK(strcmp(rebooted.items[0].id, queue.items[0].id) == 0);
    /* ACKs may arrive out of order or more than once. Preserve all other items. */
    registration_t first = queue.items[0], middle = queue.items[5], last = queue.items[REGISTRATION_CAPACITY - 1];
    CHECK(registration_remove_ack(&rebooted, middle.id, "already_registered"));
    CHECK(!registration_remove_ack(&rebooted, middle.id, "already_registered"));
    CHECK(registration_find_id(&rebooted, first.id) >= 0);
    CHECK(registration_find_id(&rebooted, last.id) >= 0);
    CHECK(registration_remove_ack(&rebooted, first.id, "created"));
    CHECK(registration_remove_ack(&rebooted, last.id, "created"));
    CHECK(rebooted.count == REGISTRATION_CAPACITY - 3);
    /* Corrupt/unknown blobs are rejected without scanning beyond their bounds. */
    before = rebooted; rebooted.count = REGISTRATION_CAPACITY + 1; CHECK(!registration_queue_valid(&rebooted));
    rebooted = before; rebooted.version++; CHECK(!registration_queue_valid(&rebooted));
    rebooted = before; memset(rebooted.items[0].id, 'A', sizeof(rebooted.items[0].id)); CHECK(!registration_queue_valid(&rebooted));
    rebooted = before; rebooted.items[1] = rebooted.items[0]; CHECK(!registration_queue_valid(&rebooted));
    registration_queue_init(&queue);
    registration_t original = item(1); CHECK(registration_push(&queue, &original));
    registration_t duplicate = original; duplicate.id[0] = 'a'; CHECK(!registration_push(&queue, &duplicate));
    original = item(2); original.model_id = 0; CHECK(!registration_push(&queue, &original));
    original = item(2); memcpy(original.address_type, "bogus", 6); CHECK(!registration_push(&queue, &original));
    original = item(2); original.address[0] = 'G'; CHECK(!registration_push(&queue, &original));
    puts("PASS: persistent queue, capacity, duplicates, ACK correlation, out-of-order ACK, corrupt blob validation");
    return 0;
}
