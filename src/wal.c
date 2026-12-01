/*
 * wal.c - O log (write-ahead log) com group commit.
 *
 * Implemente todas as funções deste arquivo.
 *
 * VOCÊ DEVE ALTERAR ESTE ARQUIVO.
 */

#include <stdlib.h>
#include <string.h>
#include "wal.h"

void wal_init(wal_t *self, disk_t *disk)
{
    self->disk = disk;

    pthread_mutex_init(&self->mutex, NULL);
    sem_init(&self->slots, 0, config.buffer_size);
    sem_init(&self->has_records, 0, 0);
    self->durable = malloc(config.clients * config.ops * sizeof(sem_t));
    for (unsigned int i = 0; i < config.clients * config.ops; i++)
        sem_init(&self->durable[i], 0, 0);
    self->buffer = malloc(config.buffer_size * sizeof(log_record_t));
    self->count = 0;
    self->next_lsn = 0;
    self->stop = 0;

    plog("[wal] Initialized\n");
}

void wal_finalize(wal_t *self)
{
    free(self->buffer);
    for (unsigned int i = 0; i < config.clients * config.ops; i++)
        sem_destroy(&self->durable[i]);
    free(self->durable);
    sem_destroy(&self->has_records);
    sem_destroy(&self->slots);
    pthread_mutex_destroy(&self->mutex);

    plog("[wal] Finalized\n");
}

long wal_append(wal_t *self, const char *from, const char *to, int amount)
{
    sem_wait(&self->slots);

    pthread_mutex_lock(&self->mutex);
    log_record_t *record = &self->buffer[self->count++];
    long lsn = self->next_lsn++;
    record->lsn = lsn;
    strcpy(record->from, from);
    strcpy(record->to, to);
    record->amount = amount;
    if (self->count == 1)
        sem_post(&self->has_records);
    pthread_mutex_unlock(&self->mutex);

    return lsn;
}

void wal_wait_durable(wal_t *self, long lsn)
{
    sem_wait(&self->durable[lsn]);
}

void * wal_writer_run(void *arg)
{
    wal_t *self = (wal_t *) arg;
    log_record_t *batch = malloc(config.buffer_size * sizeof(log_record_t));

    plog("[wal] Log writer is now running!\n");

    while (1) {
        sem_wait(&self->has_records);

        pthread_mutex_lock(&self->mutex);
        unsigned int n = self->count;
        int stop = self->stop;
        memcpy(batch, self->buffer, n * sizeof(log_record_t));
        self->count = 0;
        pthread_mutex_unlock(&self->mutex);

        if (n == 0) {
            if (stop)
                break;
            continue;
        }

        for (unsigned int i = 0; i < n; i++)
            sem_post(&self->slots);

        disk_write_batch(self->disk, batch, n);

        for (unsigned int i = 0; i < n; i++)
            sem_post(&self->durable[batch[i].lsn]);
    }

    free(batch);
    plog("[wal] Log writer has finished!\n");
    return NULL;
}

void wal_stop(wal_t *self)
{
    pthread_mutex_lock(&self->mutex);
    self->stop = 1;
    pthread_mutex_unlock(&self->mutex);
    sem_post(&self->has_records);
}
