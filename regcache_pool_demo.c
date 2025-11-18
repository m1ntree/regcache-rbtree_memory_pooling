// regcache_pool_demo.c
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/slab.h>
#include <linux/rbtree.h>
#include <linux/types.h>
#include <linux/timekeeping.h>

#include "calclock.h"

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Your Name");
MODULE_DESCRIPTION("Demonstration: pooling applied to regcache-rbtree-like node allocations");
MODULE_VERSION("0.1");

/* ============================================================
 *   1) MINI-CLONE OF regcache_rbtree_node
 * ============================================================
 *
 * This closely resembles the real struct found in:
 *   drivers/base/regmap/regcache-rbtree.c
 *
 * But simplified for benchmarking.
 */

struct regcache_demo_node {
	struct rb_node rb;        // rbtree linkage
	unsigned int base_reg;    // key (register address)
	unsigned long value;      // dummy data
};


/* ============================================================
 *   2) POOL IMPLEMENTATION (same idea as your bench_main)
 * ============================================================
 */

struct demo_pool {
	struct regcache_demo_node *nodes;
	int capacity;
	int next;
};

static struct demo_pool pool;

static int pool_init(int capacity)
{
	pool.nodes = kmalloc_array(capacity,
	                           sizeof(struct regcache_demo_node),
	                           GFP_KERNEL);
	if (!pool.nodes)
		return -ENOMEM;

	pool.capacity = capacity;
	pool.next = 0;
	return 0;
}

static void pool_destroy(void)
{
	kfree(pool.nodes);
	pool.nodes = NULL;
	pool.capacity = 0;
	pool.next = 0;
}

static struct regcache_demo_node *pool_alloc_node(void)
{
	if (pool.next >= pool.capacity)
		return NULL;
	return &pool.nodes[pool.next++];
}


/* ============================================================
 *   3) RB-TREE HELPERS (similar to regcache-rbtree)
 * ============================================================
 */

static struct rb_root root_base = RB_ROOT;
static struct rb_root root_pool = RB_ROOT;

/* Insert node into the tree, sorted by base_reg */
static void rb_insert_node(struct rb_root *root,
			   struct regcache_demo_node *new)
{
	struct rb_node **link = &root->rb_node;
	struct rb_node *parent = NULL;
	struct regcache_demo_node *entry;

	while (*link) {
		entry = rb_entry(*link, struct regcache_demo_node, rb);
		parent = *link;

		if (new->base_reg < entry->base_reg)
			link = &(*link)->rb_left;
		else if (new->base_reg > entry->base_reg)
			link = &(*link)->rb_right;
		else
			return; // duplicate key - ignore
	}

	rb_link_node(&new->rb, parent, link);
	rb_insert_color(&new->rb, root);
}

/* Lookup helper */
static struct regcache_demo_node *rb_lookup(struct rb_root *root,
					    unsigned int key)
{
	struct rb_node *node = root->rb_node;

	while (node) {
		struct regcache_demo_node *entry;
		entry = rb_entry(node, struct regcache_demo_node, rb);

		if (key < entry->base_reg)
			node = node->rb_left;
		else if (key > entry->base_reg)
			node = node->rb_right;
		else
			return entry;
	}
	return NULL;
}

/* Clear tree (baseline frees, pooled does not) */
static void rb_clear_tree(struct rb_root *root, bool baseline)
{
	struct rb_node *node = rb_first(root);

	while (node) {
		struct rb_node *next = rb_next(node);
		struct regcache_demo_node *entry =
			rb_entry(node, struct regcache_demo_node, rb);

		rb_erase(node, root);
		if (baseline)
			kfree(entry);

		node = next;
	}
}


/* ============================================================
 *   4) INSERT (baseline vs pooled)
 * ============================================================
 */

static void insert_baseline(unsigned int r)
{
	struct regcache_demo_node *n;

	n = kzalloc(sizeof(*n), GFP_KERNEL);
	if (!n)
		return;

	n->base_reg = r;
	n->value = r * 5;

	rb_insert_node(&root_base, n);
}

static void insert_pooled(unsigned int r)
{
	struct regcache_demo_node *n = pool_alloc_node();
	if (!n)
		return;

	memset(&n->rb, 0, sizeof(struct rb_node));
	n->base_reg = r;
	n->value = r * 5;

	rb_insert_node(&root_pool, n);
}


/* ============================================================
 *   5) FULL BENCHMARK (insert, lookup, delete)
 * ============================================================
 */

static void run_regcache_demo_bench(void)
{
	const int Ns[] = { 10000, 50000, 100000 };
	int j;

	pr_info("======== regcache_pool_demo: start benchmark ========\n");

	for (j = 0; j < ARRAY_SIZE(Ns); j++) {
		int N = Ns[j];
		int LOOKUPS = N * 5;

		unsigned long long ins_base_tot=0, ins_base_cnt=0;
		unsigned long long ins_pool_tot=0, ins_pool_cnt=0;

		unsigned long long look_base_tot=0, look_base_cnt=0;
		unsigned long long look_pool_tot=0, look_pool_cnt=0;

		unsigned long long del_base_tot=0, del_base_cnt=0;
		unsigned long long del_pool_tot=0, del_pool_cnt=0;

		struct timespec t[2];
		int i;

		/* ---------------- INSERT baseline ---------------- */
		root_base = RB_ROOT;

		getrawmonotonic(&t[0]);
		for (i = 0; i < N; i++)
			insert_baseline(i);
		getrawmonotonic(&t[1]);

		calclock(t, &ins_base_tot, &ins_base_cnt);

		rb_clear_tree(&root_base, true);

		/* ---------------- INSERT pooled ---------------- */
		if (pool_init(N)) {
			pr_err("regcache_pool_demo: pool_init(%d) failed\n", N);
			goto print_results;
		}

		root_pool = RB_ROOT;

		getrawmonotonic(&t[0]);
		for (i = 0; i < N; i++)
			insert_pooled(i);
		getrawmonotonic(&t[1]);

		calclock(t, &ins_pool_tot, &ins_pool_cnt);

		rb_clear_tree(&root_pool, false);
		pool_destroy();

		/* ---------------- LOOKUP baseline ---------------- */
		root_base = RB_ROOT;
		for (i = 0; i < N; i++)
			insert_baseline(i);

		getrawmonotonic(&t[0]);
		for (i = 0; i < LOOKUPS; i++)
			rb_lookup(&root_base, i % N);
		getrawmonotonic(&t[1]);

		calclock(t, &look_base_tot, &look_base_cnt);

		rb_clear_tree(&root_base, true);

		/* ---------------- LOOKUP pooled ---------------- */
		if (pool_init(N)) {
			pr_err("regcache_pool_demo: pool_init(%d) failed\n", N);
			goto print_results;
		}

		root_pool = RB_ROOT;
		for (i = 0; i < N; i++)
			insert_pooled(i);

		getrawmonotonic(&t[0]);
		for (i = 0; i < LOOKUPS; i++)
			rb_lookup(&root_pool, i % N);
		getrawmonotonic(&t[1]);

		calclock(t, &look_pool_tot, &look_pool_cnt);

		rb_clear_tree(&root_pool, false);
		pool_destroy();

		/* ---------------- DELETE baseline ---------------- */
		root_base = RB_ROOT;
		for (i = 0; i < N; i++)
			insert_baseline(i);

		getrawmonotonic(&t[0]);
		rb_clear_tree(&root_base, true);
		getrawmonotonic(&t[1]);

		calclock(t, &del_base_tot, &del_base_cnt);

		/* ---------------- DELETE pooled ---------------- */
		if (pool_init(N)) {
			pr_err("regcache_pool_demo: pool_init(%d) failed\n", N);
			goto print_results;
		}

		root_pool = RB_ROOT;
		for (i = 0; i < N; i++)
			insert_pooled(i);

		getrawmonotonic(&t[0]);
		rb_clear_tree(&root_pool, false);
		getrawmonotonic(&t[1]);

		calclock(t, &del_pool_tot, &del_pool_cnt);

		pool_destroy();


print_results:
		pr_info("N=%d INSERT   base=%llu ns pool=%llu ns\n",
			N, ins_base_tot, ins_pool_tot);

		pr_info("N=%d LOOKUP   base=%llu ns pool=%llu ns\n",
			N, look_base_tot, look_pool_tot);

		pr_info("N=%d DELETE   base=%llu ns pool=%llu ns\n",
			N, del_base_tot, del_pool_tot);
	}

	pr_info("======== regcache_pool_demo: done ========\n");
}


/* ============================================================
 *   6) MODULE INIT + EXIT
 * ============================================================
 */

static int __init regcache_pool_demo_init(void)
{
	pr_info("regcache_pool_demo: init\n");
	run_regcache_demo_bench();
	return 0;
}

static void __exit regcache_pool_demo_exit(void)
{
	pr_info("regcache_pool_demo: exit\n");
}

module_init(regcache_pool_demo_init);
module_exit(regcache_pool_demo_exit);

