// load.c: what is waited for: the disk. It answers: is it done? If not, who is told when it is?
//
// A call is made by a thread of its own, HELPERS at most. The strands that need it are in its list,
// and go back to the workers when it is done. The lock is of the run: a load is worth a file, not a
// function.
#include "tear/work/inside.h"

static void *helper(void *arg)
{
    TearStrands *r = arg;
    pthread_mutex_lock(&r->loads);
    for (;;)
    {
        TearLoad *l = r->load;
        if (!l)
        {
            if (r->closing)
            {
                break;
            }
            r->idle++;
            pthread_cond_wait(&r->more, &r->loads);
            r->idle--;
            continue;
        }
        r->load = l->next;
        r->queued--;
        pthread_mutex_unlock(&r->loads);
        l->call(l->arg);
        pthread_mutex_lock(&r->loads);
        TearStrand *s = l->waiting;
        TearGrow *g = r->grow;
        l->waiting = NULL;
        atomic_store_explicit(&l->done, 1, memory_order_release);
        pthread_mutex_unlock(&r->loads);
        for (TearStrand *next; s; s = next)
        {
            next = s->next;
            tear_let(g, s);
        }
        pthread_mutex_lock(&r->loads);
    }
    pthread_mutex_unlock(&r->loads);
    return NULL;
}

// The lock is held. 0: there is no thread to make the call.
static int begin(TearStrands *r, TearLoad *l)
{
    if (l->begun)
    {
        return 1;
    }
    if (r->idle <= r->queued && r->helpers < HELPERS &&
        !pthread_create(&r->helper[r->helpers], NULL, helper, r))
    {
        r->helpers++;
    }
    if (!r->helpers)
    {
        return 0;
    }
    l->begun = 1;
    l->next = NULL;
    if (r->load)
    {
        r->last->next = l;
    }
    else
    {
        r->load = l;
    }
    r->last = l;
    r->queued++;
    pthread_cond_signal(&r->more);
    return 1;
}

void tear_load(TearAt *a, TearLoad *l)
{
    if (!atomic_load_explicit(&l->done, memory_order_acquire))
    {
        pthread_mutex_lock(&a->run->loads);
        begin(a->run, l);
        pthread_mutex_unlock(&a->run->loads);
    }
}

void tear_need(TearAt *a, TearLoad *l)
{
    if (atomic_load_explicit(&l->done, memory_order_acquire))
    {
        return;
    }
    TearStrands *r = a->run;
    pthread_mutex_lock(&r->loads);
    if (!l->done && !begin(r, l))
    {
        l->call(l->arg); // (under the lock: nobody else makes it)
        l->begun = 1;
        atomic_store_explicit(&l->done, 1, memory_order_release);
    }
    if (l->done)
    {
        pthread_mutex_unlock(&r->loads);
        return;
    }
    a->stats.parked++;
    r->grow = a->grow;
    a->job->next = l->waiting;
    l->waiting = a->job;
    tear_hold(a->grow);
    pthread_mutex_unlock(&r->loads); // (from here another worker may have the job)
    longjmp(a->base, OUT_PARKED);
}

void loads_open(TearStrands *r)
{
    pthread_mutex_init(&r->loads, NULL);
    pthread_cond_init(&r->more, NULL);
}

void loads_close(TearStrands *r)
{
    pthread_mutex_lock(&r->loads);
    r->closing = 1;
    pthread_cond_broadcast(&r->more);
    pthread_mutex_unlock(&r->loads);
    for (uint32_t i = 0; i < r->helpers; i++)
    {
        pthread_join(r->helper[i], NULL);
    }
    pthread_cond_destroy(&r->more);
    pthread_mutex_destroy(&r->loads);
}
