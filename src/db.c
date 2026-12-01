/*
 * db.c - O banco: consultas, transferências e snapshots.
 *
 * Implemente as funções de sincronização (db_acquire_*, db_release_*,
 * db_snapshot_begin/end). As operações db_get, db_transfer e db_snapshot, no
 * final do arquivo, já estão prontas e NÃO devem ser alteradas.
 *
 * VOCÊ DEVE ALTERAR ESTE ARQUIVO.
 */

#include <stdlib.h>
#include "db.h"

/*============================================================================*
 * Trava de partição                                                          *
 *============================================================================*/

void partition_init(partition_t *self)
{
    pthread_mutex_init(&self->mutex, NULL);
    pthread_cond_init(&self->turn, NULL);
    self->next_ticket = 0;
    self->serving = 0;
    self->readers = 0;
    self->writer = 0;
}

void partition_finalize(partition_t *self)
{
    pthread_cond_destroy(&self->turn);
    pthread_mutex_destroy(&self->mutex);
}

void partition_read_lock(partition_t *self)
{
    pthread_mutex_lock(&self->mutex);
    unsigned long ticket = self->next_ticket++;
    while (ticket != self->serving || self->writer)
        pthread_cond_wait(&self->turn, &self->mutex);
    self->readers++;
    self->serving++;
    /* Se o próximo da fila também for leitor, ele pode entrar junto. */
    pthread_cond_broadcast(&self->turn);
    pthread_mutex_unlock(&self->mutex);
}

void partition_read_unlock(partition_t *self)
{
    pthread_mutex_lock(&self->mutex);
    self->readers--;
    if (self->readers == 0)
        pthread_cond_broadcast(&self->turn);
    pthread_mutex_unlock(&self->mutex);
}

void partition_write_lock(partition_t *self)
{
    pthread_mutex_lock(&self->mutex);
    unsigned long ticket = self->next_ticket++;
    while (ticket != self->serving || self->writer || self->readers > 0)
        pthread_cond_wait(&self->turn, &self->mutex);
    self->writer = 1;
    /* O próximo da fila só entra quando o escritor sair: o aviso vem no unlock. */
    self->serving++;
    pthread_mutex_unlock(&self->mutex);
}

void partition_write_unlock(partition_t *self)
{
    pthread_mutex_lock(&self->mutex);
    self->writer = 0;
    pthread_cond_broadcast(&self->turn);
    pthread_mutex_unlock(&self->mutex);
}

/*============================================================================*
 * Banco                                                                      *
 *============================================================================*/

void db_init(db_t *self, wal_t *wal)
{
    /* Cria as contas (NÃO ALTERE!). */
    char key[KEY_LEN];
    self->wal = wal;
    table_init(&self->table, config.accounts);
    for (unsigned int i = 0; i < config.accounts; i++) {
        account_key(i, key);
        table_insert(&self->table, key, INITIAL_BALANCE);
    }

    self->partitions = malloc(config.partitions * sizeof(partition_t));
    for (unsigned int i = 0; i < config.partitions; i++)
        partition_init(&self->partitions[i]);

    plog("[db] Initialized\n");
}

void db_finalize(db_t *self)
{
    for (unsigned int i = 0; i < config.partitions; i++)
        partition_finalize(&self->partitions[i]);
    free(self->partitions);

    table_finalize(&self->table);
    plog("[db] Finalized\n");
}

void db_acquire_read(db_t *self, const char *key)
{
    partition_read_lock(&self->partitions[db_partition_of(self, key)]);
}

void db_release_read(db_t *self, const char *key)
{
    partition_read_unlock(&self->partitions[db_partition_of(self, key)]);
}

void db_acquire_pair(db_t *self, const char *from, const char *to)
{
    unsigned int a = db_partition_of(self, from);
    unsigned int b = db_partition_of(self, to);

    /* Todos travam em ordem crescente de partição, o que evita deadlock. */
    if (a > b) {
        unsigned int tmp = a;
        a = b;
        b = tmp;
    }
    partition_write_lock(&self->partitions[a]);
    if (b != a)
        partition_write_lock(&self->partitions[b]);
}

void db_release_pair(db_t *self, const char *from, const char *to)
{
    unsigned int a = db_partition_of(self, from);
    unsigned int b = db_partition_of(self, to);

    partition_write_unlock(&self->partitions[a]);
    if (b != a)
        partition_write_unlock(&self->partitions[b]);
}

void db_snapshot_begin(db_t *self)
{
    /* Entra como leitor em todas as partições, na mesma ordem das
       transferências: as consultas continuam, e nenhuma transferência fica
       pela metade nem começa até db_snapshot_end(). */
    for (unsigned int i = 0; i < config.partitions; i++)
        partition_read_lock(&self->partitions[i]);
}

void db_snapshot_end(db_t *self)
{
    for (unsigned int i = 0; i < config.partitions; i++)
        partition_read_unlock(&self->partitions[i]);
}

/* --------------------------------------------------------- */
/* ATENÇÃO: Não será necessário modificar as funções abaixo! */
/* --------------------------------------------------------- */

unsigned int db_partition_of(db_t *self, const char *key)
{
    return table_hash(key) % config.partitions;
}

int db_get(db_t *self, const char *key)
{
    db_acquire_read(self, key);
    int balance = table_get(&self->table, key);
    db_release_read(self, key);
    return balance;
}

long db_transfer(db_t *self, const char *from, const char *to, int amount)
{
    long lsn = -1;

    /* Trava as duas contas e, se houver saldo, transfere e registra no log. */
    db_acquire_pair(self, from, to);
    if (table_get(&self->table, from) >= amount) {
        table_add(&self->table, from, -amount);
        table_add(&self->table, to, amount);
        lsn = wal_append(self->wal, from, to, amount);
    }
    db_release_pair(self, from, to);

    /* Só confirma ao cliente depois que o registro estiver em disco. */
    if (lsn >= 0)
        wal_wait_durable(self->wal, lsn);

    return lsn;
}

double db_snapshot(db_t *self, int *balances)
{
    double start = now_ms();
    db_snapshot_begin(self);
    double waited = now_ms() - start;

    for (unsigned int i = 0; i < table_size(&self->table); i++)
        balances[i] = table_value_at(&self->table, i);

    db_snapshot_end(self);
    return waited;
}
