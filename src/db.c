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

    self->rwlock = malloc((size_t) config.partitions * sizeof *self->rwlock);
    self->sslock = malloc((size_t) config.partitions * sizeof *self->sslock);

    for (int i = 0; i < config.partitions; i++) {
        pthread_rwlock_init(&self->rwlock[i], NULL);
        pthread_mutex_init(&self->sslock[i], NULL);        
    }

    plog("[db] Initialized\n");
}

void db_finalize(db_t *self)
{
    /* TODO: Adicionar código aqui se necessário! */
    for (int i = 0; i < config.partitions; i++) {
      pthread_rwlock_destroy(&self->rwlock[i]);
      pthread_mutex_destroy(&self->sslock[i]);
    }
    free(self->rwlock);
    free(self->sslock);

    table_finalize(&self->table);
    plog("[db] Finalized\n");
}

void db_acquire_read(db_t *self, const char *key)
{
    unsigned int i = db_partition_of(self, key);
    pthread_rwlock_rdlock(&self->rwlock[i]);
}

void db_release_read(db_t *self, const char *key)
{
    unsigned int i = db_partition_of(self, key);
    pthread_rwlock_unlock(&self->rwlock[i]);
}

void db_acquire_pair(db_t *self, const char *from, const char *to)
{
    unsigned int i_from = db_partition_of(self, from);
    unsigned int i_to = db_partition_of(self, to);
    
    unsigned int i_max, i_min;
    if (i_from > i_to) {
      i_max = i_from;
      i_min = i_to;
    } else {
      i_max = i_to;
      i_min = i_from;
    }
    
    pthread_rwlock_wrlock(&self->rwlock[i_min]);
    if (i_from != i_to) pthread_rwlock_wrlock(&self->rwlock[i_max]);

    pthread_mutex_lock(&self->sslock[0]);
}

void db_release_pair(db_t *self, const char *from, const char *to)
{
    unsigned int i_from = db_partition_of(self, from);
    unsigned int i_to = db_partition_of(self, to);
    
    pthread_rwlock_unlock(&self->rwlock[i_from]);
    if (i_from != i_to) pthread_rwlock_unlock(&self->rwlock[i_to]);
    pthread_mutex_unlock(&self->sslock[0]);
}

void db_snapshot_begin(db_t *self)
{
/*    int partition_size = config.accounts / config.partitions;
    char key[KEY_LEN];

    for (int i = 0; i < config.partitions; i += partition_size) {
      account_key(i, key);
      db_acquire_read(self, key);
    }
*/
    pthread_mutex_lock(&self->sslock[0]);
}

void db_snapshot_end(db_t *self)
{
    pthread_mutex_unlock(&self->sslock[0]);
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
