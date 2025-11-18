#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/slab.h>
#include <linux/rbtree.h>
#include <linux/types.h>
#include <linux/time.h>
#include <linux/timekeeping.h>

#include "calclock.h"

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Your Name");
MODULE_DESCRIPTION("RB-tree baseline vs pooled allocation benchmark (insert, lookup, delete, with calclock + getrawmonotonic)");
MODULE_VERSION("0.2");

/* ------------------ Data structures ------------------ */

struct bench_node {
	int key;
	long value;
	struct rb_node rb;
};

struct bench_pool {
	struct bench_node *nodes;
	int capacity;
	int next_idx;
};

static struct rb_root root_baseline = RB_ROOT;
static struct rb_root root_pooled   = RB_ROOT;
static struct bench_pool pool;

/* ------------------ RB-tree helpers ------------------ */

static void rb_insert_node(struct rb_root *root, struct bench_node *node)
{
	struct rb_node **link = &root->rb_node;
	struct rb_node *parent = NULL;

	while (*link) {
		struct bench_node *cur = rb_entry(*link, struct bench_node, rb);

		parent = *link;
		if (node->key < cur->key)
			link = &(*link)->rb_left;
		else if (node->key > cur->key)
			link = &(*link)->rb_right;
		else
			/* duplicate key: ignore insert for benchmark */
			return;
	}

	rb_link_node(&node->rb, parent, link);
	rb_insert_color(&node->rb, root);
}

/* Search by key in an rbtree of bench_node */
static struct bench_node *rb_search(struct rb_root *root, int key)
{
	struct rb_node *node = root->rb_node;

	while (node) {
		struct bench_node *bn = rb_entry(node, struct bench_node, rb);

		if (key < bn->key)
			node = node->rb_left;
		else if (key > bn->key)
			node = node->rb_right;
		else
			return bn; /* found */
	}
	return NULL; /* not found (should not happen in our benchmark) */
}

/*
 * Clear the tree.
 * If baseline == true, kfree() each node.
 * If baseline == false, nodes come from the pool, so we only erase.
 */
static void rb_clear_tree(struct rb_root *root, bool baseline)
{
	struct rb_node *node = rb_first(root);

	while (node) {
		struct rb_node *next = rb_next(node);
		struct bench_node *bn = rb_entry(node, struct bench_node, rb);

		rb_erase(node, root);
		if (baseline)
			kfree(bn);
		node = next;
	}
}

/* ------------------ Baseline: kmalloc per node ------------------ */

static void insert_baseline(int key, long value)
{
	struct bench_node *node;

	node = kmalloc(sizeof(*node), GFP_KERNEL);
	if (!node)
		return;

	node->key = key;
	node->value = value;
	RB_CLEAR_NODE(&node->rb);

	rb_insert_node(&root_baseline, node);
}

/* ------------------ Pooled allocation ------------------ */

static int pool_init(int capacity)
{
	pool.nodes = kmalloc_array(capacity, sizeof(*pool.nodes), GFP_KERNEL);
	if (!pool.nodes)
		return -ENOMEM;

	pool.capacity = capacity;
	pool.next_idx = 0;
	return 0;
}

static void pool_destroy(void)
{
	kfree(pool.nodes);
	pool.nodes = NULL;
	pool.capacity = 0;
	pool.next_idx = 0;
}

static struct bench_node *pool_alloc_node(void)
{
	if (pool.next_idx >= pool.capacity)
		return NULL;
	return &pool.nodes[pool.next_idx++];
}

static void insert_pooled(int key, long value)
{
	struct bench_node *node = pool_alloc_node();

	if (!node)
		return;

	node->key = key;
	node->value = value;
	RB_CLEAR_NODE(&node->rb);

	rb_insert_node(&root_pooled, node);
}

/* ------------------ Benchmark logic (insert, lookup, delete) ------------------ */

static void run_rbtree_pool_bench(void)
{
	/* N values to test – kept reasonable to avoid huge kmallocs */
	const int Ns[] = { 10000, 50000, 100000 };
	int i, j;

	pr_info("rbtree_pool_bench: starting benchmark\n");

	for (j = 0; j < ARRAY_SIZE(Ns); j++) {
		int N = Ns[j];
		int LOOKUPS = N * 5; /* number of lookup operations */

		struct timespec myclock[2];

		/* totals for each operation and variant */
		unsigned long long ins_base_total = 0, ins_base_count = 0;
		unsigned long long ins_pool_total = 0, ins_pool_count = 0;

		unsigned long long look_base_total = 0, look_base_count = 0;
		unsigned long long look_pool_total = 0, look_pool_count = 0;

		unsigned long long del_base_total = 0, del_base_count = 0;
		unsigned long long del_pool_total = 0, del_pool_count = 0;

		/* ----------------- INSERT benchmark ----------------- */

		/* baseline insert */
		root_baseline = RB_ROOT;

		getrawmonotonic(&myclock[0]);
		for (i = 0; i < N; i++)
			insert_baseline(i, i);
		getrawmonotonic(&myclock[1]);

		calclock(myclock, &ins_base_total, &ins_base_count);
		rb_clear_tree(&root_baseline, true);

		/* pooled insert */
		if (pool_init(N)) {
			pr_err("rbtree_pool_bench: pool_init(%d) failed (insert)\n", N);
			goto print_results;
		}

		root_pooled = RB_ROOT;

		getrawmonotonic(&myclock[0]);
		for (i = 0; i < N; i++)
			insert_pooled(i, i);
		getrawmonotonic(&myclock[1]);

		calclock(myclock, &ins_pool_total, &ins_pool_count);
		rb_clear_tree(&root_pooled, false);
		pool_destroy();

		/* ----------------- LOOKUP benchmark ----------------- */

		/* baseline lookup: rebuild tree first */
		root_baseline = RB_ROOT;
		for (i = 0; i < N; i++)
			insert_baseline(i, i);

		getrawmonotonic(&myclock[0]);
		for (i = 0; i < LOOKUPS; i++) {
			int key = i % N;
			rb_search(&root_baseline, key);
		}
		getrawmonotonic(&myclock[1]);

		calclock(myclock, &look_base_total, &look_base_count);
		rb_clear_tree(&root_baseline, true);

		/* pooled lookup: rebuild tree with pool */
		if (pool_init(N)) {
			pr_err("rbtree_pool_bench: pool_init(%d) failed (lookup)\n", N);
			goto print_results;
		}

		root_pooled = RB_ROOT;
		for (i = 0; i < N; i++)
			insert_pooled(i, i);

		getrawmonotonic(&myclock[0]);
		for (i = 0; i < LOOKUPS; i++) {
			int key = i % N;
			rb_search(&root_pooled, key);
		}
		getrawmonotonic(&myclock[1]);

		calclock(myclock, &look_pool_total, &look_pool_count);
		rb_clear_tree(&root_pooled, false);
		pool_destroy();

		/* ----------------- DELETE benchmark ----------------- */

		/* baseline delete: time rb_clear_tree with kfree */
		root_baseline = RB_ROOT;
		for (i = 0; i < N; i++)
			insert_baseline(i, i);

		getrawmonotonic(&myclock[0]);
		rb_clear_tree(&root_baseline, true);
		getrawmonotonic(&myclock[1]);

		calclock(myclock, &del_base_total, &del_base_count);

		/* pooled delete: time rb_clear_tree without kfree */
		if (pool_init(N)) {
			pr_err("rbtree_pool_bench: pool_init(%d) failed (delete)\n", N);
			goto print_results;
		}

		root_pooled = RB_ROOT;
		for (i = 0; i < N; i++)
			insert_pooled(i, i);

		getrawmonotonic(&myclock[0]);
		rb_clear_tree(&root_pooled, false);
		getrawmonotonic(&myclock[1]);

		calclock(myclock, &del_pool_total, &del_pool_count);
		pool_destroy();

print_results:
		/* Avoid divide-by-zero just in case */
		if (ins_base_count == 0) ins_base_count = 1;
		if (ins_pool_count == 0) ins_pool_count = 1;
		if (look_base_count == 0) look_base_count = 1;
		if (look_pool_count == 0) look_pool_count = 1;
		if (del_base_count == 0) del_base_count = 1;
		if (del_pool_count == 0) del_pool_count = 1;

		pr_info("rbtree_pool_bench: N=%d INSERT  baseline=%llu ns, pooled=%llu ns "
			"(per ins: base=%llu ns, pool=%llu ns)\n",
			N,
			ins_base_total, ins_pool_total,
			(ins_base_total / N),
			(ins_pool_total / N));

		pr_info("rbtree_pool_bench: N=%d LOOKUP  baseline=%llu ns, pooled=%llu ns "
			"(per lookup: base=%llu ns, pool=%llu ns)\n",
			N,
			look_base_total, look_pool_total,
			(look_base_total / LOOKUPS),
			(look_pool_total / LOOKUPS));

		pr_info("rbtree_pool_bench: N=%d DELETE  baseline=%llu ns, pooled=%llu ns "
			"(per node: base=%llu ns, pool=%llu ns)\n",
			N,
			del_base_total, del_pool_total,
			(del_base_total / N),
			(del_pool_total / N));
	}

	pr_info("rbtree_pool_bench: benchmark done\n");
}

/* ------------------ Module init/exit ------------------ */

static int __init rbtree_pool_bench_init(void)
{
	pr_info("rbtree_pool_bench: init\n");
	run_rbtree_pool_bench();
	return 0;
}

static void __exit rbtree_pool_bench_exit(void)
{
	pr_info("rbtree_pool_bench: exit\n");
}

module_init(rbtree_pool_bench_init);
module_exit(rbtree_pool_bench_exit);
