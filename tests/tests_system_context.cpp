// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief Tests for @ref b_system_context.
 * @author Jakob Bornecrantz <tbornecrantz@nvidia.com>
 */

#include "xrt/xrt_system_context.h"

#include "b_system_context.h"

#include "glue/g_system_node.hpp"

#include "catch_amalgamated.hpp"

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>


namespace {

struct EventLog
{
	std::mutex mutex;
	std::vector<std::string> events;
	std::atomic<int> break_apart_count{0};
	std::atomic<int> destroy_count{0};

	void
	record(const std::string &event, bool is_break_apart)
	{
		if (is_break_apart) {
			break_apart_count.fetch_add(1, std::memory_order_seq_cst);
		} else {
			destroy_count.fetch_add(1, std::memory_order_seq_cst);
		}
		std::lock_guard<std::mutex> lock(mutex);
		events.push_back(event);
	}
};

struct TestNode : public xrt::util::SystemNodeBase<TestNode>
{
	std::string name;
	EventLog *log = nullptr;
	std::atomic<int> break_apart_calls{0};
	std::atomic<int> destroy_calls{0};

	xrt_system_node *
	node_ptr()
	{
		return getSystemNode();
	}

	void
	breakApart()
	{
		break_apart_calls.fetch_add(1, std::memory_order_seq_cst);
		if (log != nullptr) {
			log->record(name + ":break_apart", true);
		}
	}

	static void
	destroySystemNode(xrt_system_node *n)
	{
		auto *self = fromSystemNode(n);
		self->destroy_calls.fetch_add(1, std::memory_order_seq_cst);
		if (self->log != nullptr) {
			self->log->record(self->name + ":destroy", false);
		}
	}

	void
	init(const std::string &node_name, EventLog *event_log)
	{
		name = node_name;
		log = event_log;
		break_apart_calls.store(0);
		destroy_calls.store(0);
	}
};

} // namespace


TEST_CASE("system_context_empty")
{
	b_system_context bsctx;
	REQUIRE(b_system_context_init(&bsctx));
	b_system_context_fini(&bsctx);
}

TEST_CASE("system_context_lifo_two_phase_teardown")
{
	b_system_context bsctx;
	REQUIRE(b_system_context_init(&bsctx));

	EventLog log;

	SECTION("all break_apart run in LIFO order before any destroy")
	{
		TestNode a, b, c;
		a.init("a", &log);
		b.init("b", &log);
		c.init("c", &log);

		REQUIRE(xrt_system_context_node_add(&bsctx.base, a.node_ptr()) == XRT_SUCCESS);
		REQUIRE(xrt_system_context_node_add(&bsctx.base, b.node_ptr()) == XRT_SUCCESS);
		REQUIRE(xrt_system_context_node_add(&bsctx.base, c.node_ptr()) == XRT_SUCCESS);

		b_system_context_fini(&bsctx);

		std::vector<std::string> expected = {
		    "c:break_apart", "b:break_apart", "a:break_apart", "c:destroy", "b:destroy", "a:destroy",
		};
		CHECK(log.events == expected);
	}

	SECTION("array grows beyond initial capacity preserving LIFO order")
	{
		constexpr int kNodeCount = 12;
		std::vector<TestNode> nodes(kNodeCount);
		for (int i = 0; i < kNodeCount; i++) {
			nodes[i].init("n" + std::to_string(i), &log);
			REQUIRE(xrt_system_context_node_add(&bsctx.base, nodes[i].node_ptr()) == XRT_SUCCESS);
		}

		b_system_context_fini(&bsctx);

		std::vector<std::string> expected;
		for (int i = kNodeCount - 1; i >= 0; i--) {
			expected.push_back("n" + std::to_string(i) + ":break_apart");
		}
		for (int i = kNodeCount - 1; i >= 0; i--) {
			expected.push_back("n" + std::to_string(i) + ":destroy");
		}
		CHECK(log.events == expected);
	}
}

TEST_CASE("system_context_node_remove_and_readd")
{
	b_system_context bsctx;
	REQUIRE(b_system_context_init(&bsctx));

	EventLog log;
	TestNode a, b, c, d;
	a.init("a", &log);
	b.init("b", &log);
	c.init("c", &log);
	d.init("d", &log);

	REQUIRE(xrt_system_context_node_add(&bsctx.base, a.node_ptr()) == XRT_SUCCESS);
	REQUIRE(xrt_system_context_node_add(&bsctx.base, b.node_ptr()) == XRT_SUCCESS);
	REQUIRE(xrt_system_context_node_add(&bsctx.base, c.node_ptr()) == XRT_SUCCESS);
	REQUIRE(xrt_system_context_node_add(&bsctx.base, d.node_ptr()) == XRT_SUCCESS);

	SECTION("removing first node prevents teardown and preserves LIFO order")
	{
		REQUIRE(xrt_system_context_node_remove(&bsctx.base, a.node_ptr()) == XRT_SUCCESS);

		b_system_context_fini(&bsctx);

		std::vector<std::string> expected = {
		    "d:break_apart", "c:break_apart", "b:break_apart", "d:destroy", "c:destroy", "b:destroy",
		};
		CHECK(log.events == expected);
		CHECK(a.break_apart_calls.load() == 0);
		CHECK(a.destroy_calls.load() == 0);
	}

	SECTION("removing middle node prevents teardown and preserves LIFO order")
	{
		REQUIRE(xrt_system_context_node_remove(&bsctx.base, b.node_ptr()) == XRT_SUCCESS);

		b_system_context_fini(&bsctx);

		std::vector<std::string> expected = {
		    "d:break_apart", "c:break_apart", "a:break_apart", "d:destroy", "c:destroy", "a:destroy",
		};
		CHECK(log.events == expected);
		CHECK(b.break_apart_calls.load() == 0);
		CHECK(b.destroy_calls.load() == 0);
	}

	SECTION("removing last node prevents teardown and preserves LIFO order")
	{
		REQUIRE(xrt_system_context_node_remove(&bsctx.base, d.node_ptr()) == XRT_SUCCESS);

		b_system_context_fini(&bsctx);

		std::vector<std::string> expected = {
		    "c:break_apart", "b:break_apart", "a:break_apart", "c:destroy", "b:destroy", "a:destroy",
		};
		CHECK(log.events == expected);
		CHECK(d.break_apart_calls.load() == 0);
		CHECK(d.destroy_calls.load() == 0);
	}

	SECTION("removing all nodes leaves nothing to tear down")
	{
		REQUIRE(xrt_system_context_node_remove(&bsctx.base, a.node_ptr()) == XRT_SUCCESS);
		REQUIRE(xrt_system_context_node_remove(&bsctx.base, b.node_ptr()) == XRT_SUCCESS);
		REQUIRE(xrt_system_context_node_remove(&bsctx.base, c.node_ptr()) == XRT_SUCCESS);
		REQUIRE(xrt_system_context_node_remove(&bsctx.base, d.node_ptr()) == XRT_SUCCESS);

		b_system_context_fini(&bsctx);

		CHECK(log.events.empty());
		CHECK(a.break_apart_calls.load() == 0);
		CHECK(a.destroy_calls.load() == 0);
		CHECK(b.break_apart_calls.load() == 0);
		CHECK(b.destroy_calls.load() == 0);
		CHECK(c.break_apart_calls.load() == 0);
		CHECK(c.destroy_calls.load() == 0);
		CHECK(d.break_apart_calls.load() == 0);
		CHECK(d.destroy_calls.load() == 0);
	}

	SECTION("re-adding a removed node appends it to registration order")
	{
		REQUIRE(xrt_system_context_node_remove(&bsctx.base, b.node_ptr()) == XRT_SUCCESS);
		REQUIRE(xrt_system_context_node_add(&bsctx.base, b.node_ptr()) == XRT_SUCCESS);

		b_system_context_fini(&bsctx);

		std::vector<std::string> expected = {
		    "b:break_apart", "d:break_apart", "c:break_apart", "a:break_apart",
		    "b:destroy",     "d:destroy",     "c:destroy",     "a:destroy",
		};
		CHECK(log.events == expected);
	}
}

TEST_CASE("system_context_errors")
{
	b_system_context bsctx;
	REQUIRE(b_system_context_init(&bsctx));

	EventLog log;
	TestNode a, b;
	a.init("a", &log);
	b.init("b", &log);

	SECTION("node with null break_apart is rejected")
	{
		xrt_system_node invalid = *a.node_ptr();
		invalid.break_apart = nullptr;

		CHECK(xrt_system_context_node_add(&bsctx.base, &invalid) == XRT_ERROR_INVALID_ARGUMENT);
	}

	SECTION("node with null destroy is rejected")
	{
		xrt_system_node invalid = *a.node_ptr();
		invalid.destroy = nullptr;

		CHECK(xrt_system_context_node_add(&bsctx.base, &invalid) == XRT_ERROR_INVALID_ARGUMENT);
	}

	SECTION("duplicate add is rejected")
	{
		REQUIRE(xrt_system_context_node_add(&bsctx.base, a.node_ptr()) == XRT_SUCCESS);
		CHECK(xrt_system_context_node_add(&bsctx.base, a.node_ptr()) == XRT_ERROR_SYSTEM_NODE_ALREADY_ADDED);
	}

	SECTION("removing unknown or already-removed node is rejected")
	{
		CHECK(xrt_system_context_node_remove(&bsctx.base, a.node_ptr()) == XRT_ERROR_SYSTEM_NODE_NOT_ADDED);

		REQUIRE(xrt_system_context_node_add(&bsctx.base, a.node_ptr()) == XRT_SUCCESS);
		CHECK(xrt_system_context_node_remove(&bsctx.base, b.node_ptr()) == XRT_ERROR_SYSTEM_NODE_NOT_ADDED);

		REQUIRE(xrt_system_context_node_remove(&bsctx.base, a.node_ptr()) == XRT_SUCCESS);
		CHECK(xrt_system_context_node_remove(&bsctx.base, a.node_ptr()) == XRT_ERROR_SYSTEM_NODE_NOT_ADDED);
	}

	b_system_context_fini(&bsctx);
}

TEST_CASE("system_context_max_nodes")
{
	b_system_context bsctx;
	REQUIRE(b_system_context_init(&bsctx));

	std::atomic<int> destroy_count{0};
	static std::atomic<int> *s_destroy_count = nullptr;
	s_destroy_count = &destroy_count;

	std::vector<xrt_system_node> nodes(B_SYSTEM_CONTEXT_MAX_NODES + 1);
	for (auto &node : nodes) {
		node.break_apart = [](xrt_system_node *) {};
		node.destroy = [](xrt_system_node *) { s_destroy_count->fetch_add(1); };
	}

	for (size_t i = 0; i < B_SYSTEM_CONTEXT_MAX_NODES; i++) {
		REQUIRE(xrt_system_context_node_add(&bsctx.base, &nodes[i]) == XRT_SUCCESS);
	}
	CHECK(xrt_system_context_node_add(&bsctx.base, &nodes[B_SYSTEM_CONTEXT_MAX_NODES]) ==
	      XRT_ERROR_SYSTEM_CONTEXT_LIMIT_REACHED);

	b_system_context_fini(&bsctx);

	CHECK(destroy_count.load() == B_SYSTEM_CONTEXT_MAX_NODES);
	s_destroy_count = nullptr;
}

TEST_CASE("system_context_change_sections_running")
{
	b_system_context bsctx;
	REQUIRE(b_system_context_init(&bsctx));

	SECTION("single holder")
	{
		bool entered = false;
		REQUIRE(xrt_system_context_change_enter(&bsctx.base, &entered) == XRT_SUCCESS);
		CHECK(entered);
		REQUIRE(xrt_system_context_change_leave(&bsctx.base) == XRT_SUCCESS);
	}

	SECTION("multiple concurrent holders")
	{
		constexpr int kHolders = 4;
		std::atomic<int> ready_count{0};
		std::atomic<int> entered_count{0};
		std::atomic<bool> release{false};
		std::atomic<int> errors{0};

		std::vector<std::thread> threads;
		threads.reserve(kHolders);
		for (int i = 0; i < kHolders; i++) {
			threads.emplace_back([&]() {
				bool entered = false;
				if (xrt_system_context_change_enter(&bsctx.base, &entered) != XRT_SUCCESS || !entered) {
					errors.fetch_add(1, std::memory_order_relaxed);
					ready_count.fetch_add(1, std::memory_order_release);
					return;
				}
				entered_count.fetch_add(1, std::memory_order_relaxed);
				ready_count.fetch_add(1, std::memory_order_release);
				while (!release.load(std::memory_order_acquire)) {
					std::this_thread::yield();
				}
				if (xrt_system_context_change_leave(&bsctx.base) != XRT_SUCCESS) {
					errors.fetch_add(1, std::memory_order_relaxed);
				}
			});
		}

		while (ready_count.load(std::memory_order_acquire) < kHolders) {
			std::this_thread::yield();
		}

		release.store(true, std::memory_order_release);
		for (auto &t : threads) {
			t.join();
		}

		CHECK(entered_count.load() == kHolders);
		CHECK(errors.load() == 0);
	}

	b_system_context_fini(&bsctx);
}

TEST_CASE("system_context_breaking_apart_change_enter")
{
	struct ProbeNode : public xrt::util::SystemNodeBase<ProbeNode>
	{
		xrt_system_context *xsctx = nullptr;
		xrt_result_t probe_res = XRT_ERROR_INVALID_ARGUMENT;
		bool probe_entered = true;
		int break_apart_calls = 0;

		void
		breakApart()
		{
			break_apart_calls++;
			probe_res = xrt_system_context_change_enter(xsctx, &probe_entered);
		}

		static void
		destroySystemNode(xrt_system_node *n)
		{
			(void)n;
		}
	};

	b_system_context bsctx;
	REQUIRE(b_system_context_init(&bsctx));

	ProbeNode probe;
	probe.xsctx = &bsctx.base;

	REQUIRE(xrt_system_context_node_add(&bsctx.base, probe.getSystemNode()) == XRT_SUCCESS);

	b_system_context_fini(&bsctx);

	CHECK(probe.break_apart_calls == 1);
	CHECK(probe.probe_res == XRT_SUCCESS);
	CHECK(!probe.probe_entered);
}

TEST_CASE("system_context_draining")
{
	b_system_context bsctx;
	REQUIRE(b_system_context_init(&bsctx));

	EventLog log;
	TestNode n1, n2, n3;
	n1.init("n1", &log);
	n2.init("n2", &log);
	n3.init("n3", &log);

	REQUIRE(xrt_system_context_node_add(&bsctx.base, n1.node_ptr()) == XRT_SUCCESS);
	REQUIRE(xrt_system_context_node_add(&bsctx.base, n2.node_ptr()) == XRT_SUCCESS);

	std::atomic<bool> worker_entered{false};
	std::atomic<bool> draining_observed{false};

	std::atomic<xrt_result_t> enter_res{XRT_ERROR_INVALID_ARGUMENT};
	std::atomic<bool> entered_flag{false};
	std::atomic<int> break_apart_before_mutations{-1};
	std::atomic<int> break_apart_after_mutations{-1};
	std::atomic<xrt_result_t> add_res{XRT_ERROR_INVALID_ARGUMENT};
	std::atomic<xrt_result_t> remove_res{XRT_ERROR_INVALID_ARGUMENT};
	std::atomic<xrt_result_t> leave_res{XRT_ERROR_INVALID_ARGUMENT};

	std::thread worker([&]() {
		bool entered = false;
		xrt_result_t res = xrt_system_context_change_enter(&bsctx.base, &entered);
		enter_res.store(res, std::memory_order_relaxed);
		entered_flag.store(entered, std::memory_order_relaxed);
		worker_entered.store(true, std::memory_order_release);

		if (res != XRT_SUCCESS || !entered) {
			return;
		}

		while (!draining_observed.load(std::memory_order_acquire)) {
			std::this_thread::yield();
		}

		break_apart_before_mutations.store(log.break_apart_count.load(std::memory_order_seq_cst),
		                                   std::memory_order_relaxed);

		// While DRAINING, an in-flight change holder can still add and remove nodes.
		add_res.store(xrt_system_context_node_add(&bsctx.base, n3.node_ptr()), std::memory_order_relaxed);
		remove_res.store(xrt_system_context_node_remove(&bsctx.base, n2.node_ptr()), std::memory_order_relaxed);

		break_apart_after_mutations.store(log.break_apart_count.load(std::memory_order_seq_cst),
		                                  std::memory_order_relaxed);

		leave_res.store(xrt_system_context_change_leave(&bsctx.base), std::memory_order_relaxed);
	});

	while (!worker_entered.load(std::memory_order_acquire)) {
		std::this_thread::yield();
	}

	if (enter_res.load(std::memory_order_relaxed) != XRT_SUCCESS || !entered_flag.load(std::memory_order_relaxed)) {
		worker.join();
		b_system_context_fini(&bsctx);
		REQUIRE(enter_res.load() == XRT_SUCCESS);
		REQUIRE(entered_flag.load());
	}

	std::thread fini_thread([&]() { b_system_context_fini(&bsctx); });

	// Probe until fini_thread transitions the context into DRAINING.
	xrt_result_t probe_enter_res = XRT_SUCCESS;
	xrt_result_t probe_leave_res = XRT_SUCCESS;
	for (;;) {
		bool probe_entered = true;
		probe_enter_res = xrt_system_context_change_enter(&bsctx.base, &probe_entered);
		if (probe_enter_res != XRT_SUCCESS || !probe_entered) {
			break;
		}
		probe_leave_res = xrt_system_context_change_leave(&bsctx.base);
		if (probe_leave_res != XRT_SUCCESS) {
			break;
		}
		std::this_thread::yield();
	}

	// break_apart must not have started while the worker is still in its change section.
	int break_apart_while_draining = log.break_apart_count.load(std::memory_order_seq_cst);

	draining_observed.store(true, std::memory_order_release);

	worker.join();
	fini_thread.join();

	CHECK(probe_enter_res == XRT_SUCCESS);
	CHECK(probe_leave_res == XRT_SUCCESS);
	CHECK(break_apart_while_draining == 0);
	CHECK(enter_res.load() == XRT_SUCCESS);
	CHECK(entered_flag.load());
	CHECK(break_apart_before_mutations.load() == 0);
	CHECK(break_apart_after_mutations.load() == 0);
	CHECK(add_res.load() == XRT_SUCCESS);
	CHECK(remove_res.load() == XRT_SUCCESS);
	CHECK(leave_res.load() == XRT_SUCCESS);

	std::vector<std::string> expected = {
	    "n3:break_apart",
	    "n1:break_apart",
	    "n3:destroy",
	    "n1:destroy",
	};
	CHECK(log.events == expected);
	CHECK(n2.break_apart_calls.load() == 0);
	CHECK(n2.destroy_calls.load() == 0);
}

TEST_CASE("system_context_concurrent_stress")
{
	constexpr int kNumWorkers = 4;
	constexpr int kMinIterations = 50;

	struct WorkerGroupNode : public xrt::util::SystemNodeBase<WorkerGroupNode>
	{
		std::vector<std::thread> workers;

		xrt_system_node *
		node_ptr()
		{
			return getSystemNode();
		}

		void
		breakApart()
		{
			for (auto &t : workers) {
				if (t.joinable()) {
					t.join();
				}
			}
		}

		static void
		destroySystemNode(xrt_system_node *n)
		{
			(void)n;
		}
	};

	SECTION("add and remove inside each change section")
	{
		b_system_context bsctx;
		REQUIRE(b_system_context_init(&bsctx));

		EventLog log;
		TestNode base_a, base_b;
		base_a.init("base_a", &log);
		base_b.init("base_b", &log);

		WorkerGroupNode group;

		REQUIRE(xrt_system_context_node_add(&bsctx.base, base_a.node_ptr()) == XRT_SUCCESS);
		REQUIRE(xrt_system_context_node_add(&bsctx.base, base_b.node_ptr()) == XRT_SUCCESS);
		REQUIRE(xrt_system_context_node_add(&bsctx.base, group.node_ptr()) == XRT_SUCCESS);

		std::vector<TestNode> worker_nodes(kNumWorkers);
		std::atomic<int> worker_iters[kNumWorkers];
		std::atomic<bool> worker_done[kNumWorkers];
		std::atomic<int> errors{0};

		for (int w = 0; w < kNumWorkers; w++) {
			worker_nodes[w].init("w" + std::to_string(w), &log);
			worker_iters[w].store(0, std::memory_order_relaxed);
			worker_done[w].store(false, std::memory_order_relaxed);
		}

		group.workers.reserve(kNumWorkers);
		for (int w = 0; w < kNumWorkers; w++) {
			group.workers.emplace_back([&, w]() {
				for (;;) {
					bool entered = false;
					if (xrt_system_context_change_enter(&bsctx.base, &entered) != XRT_SUCCESS) {
						errors.fetch_add(1, std::memory_order_relaxed);
						break;
					}
					if (!entered) {
						break;
					}

					if (xrt_system_context_node_add(&bsctx.base, worker_nodes[w].node_ptr()) !=
					    XRT_SUCCESS) {
						errors.fetch_add(1, std::memory_order_relaxed);
					}
					if (xrt_system_context_node_remove(&bsctx.base, worker_nodes[w].node_ptr()) !=
					    XRT_SUCCESS) {
						errors.fetch_add(1, std::memory_order_relaxed);
					}
					if (xrt_system_context_change_leave(&bsctx.base) != XRT_SUCCESS) {
						errors.fetch_add(1, std::memory_order_relaxed);
					}

					worker_iters[w].fetch_add(1, std::memory_order_release);
				}
				worker_done[w].store(true, std::memory_order_release);
			});
		}

		for (int w = 0; w < kNumWorkers; w++) {
			while (worker_iters[w].load(std::memory_order_acquire) < kMinIterations &&
			       !worker_done[w].load(std::memory_order_acquire)) {
				std::this_thread::yield();
			}
		}

		b_system_context_fini(&bsctx);

		CHECK(errors.load() == 0);
		for (int w = 0; w < kNumWorkers; w++) {
			CHECK(worker_iters[w].load() >= kMinIterations);
			CHECK(worker_nodes[w].break_apart_calls.load() == 0);
			CHECK(worker_nodes[w].destroy_calls.load() == 0);
		}

		std::vector<std::string> expected = {
		    "base_b:break_apart",
		    "base_a:break_apart",
		    "base_b:destroy",
		    "base_a:destroy",
		};
		CHECK(log.events == expected);
	}

	SECTION("toggle node registration across change sections until teardown")
	{
		b_system_context bsctx;
		REQUIRE(b_system_context_init(&bsctx));

		EventLog log;
		WorkerGroupNode group;
		REQUIRE(xrt_system_context_node_add(&bsctx.base, group.node_ptr()) == XRT_SUCCESS);

		std::vector<TestNode> worker_nodes(kNumWorkers);
		std::atomic<int> worker_iters[kNumWorkers];
		std::atomic<bool> worker_present[kNumWorkers];
		std::atomic<bool> worker_done[kNumWorkers];
		std::atomic<int> errors{0};

		for (int w = 0; w < kNumWorkers; w++) {
			worker_nodes[w].init("t" + std::to_string(w), &log);
			worker_iters[w].store(0, std::memory_order_relaxed);
			worker_present[w].store(false, std::memory_order_relaxed);
			worker_done[w].store(false, std::memory_order_relaxed);
		}

		group.workers.reserve(kNumWorkers);
		for (int w = 0; w < kNumWorkers; w++) {
			group.workers.emplace_back([&, w]() {
				bool present = false;
				for (;;) {
					bool entered = false;
					if (xrt_system_context_change_enter(&bsctx.base, &entered) != XRT_SUCCESS) {
						errors.fetch_add(1, std::memory_order_relaxed);
						break;
					}
					if (!entered) {
						break;
					}

					if (!present) {
						if (xrt_system_context_node_add(
						        &bsctx.base, worker_nodes[w].node_ptr()) != XRT_SUCCESS) {
							errors.fetch_add(1, std::memory_order_relaxed);
						} else {
							present = true;
						}
					} else {
						if (xrt_system_context_node_remove(
						        &bsctx.base, worker_nodes[w].node_ptr()) != XRT_SUCCESS) {
							errors.fetch_add(1, std::memory_order_relaxed);
						} else {
							present = false;
						}
					}

					worker_present[w].store(present, std::memory_order_relaxed);

					if (xrt_system_context_change_leave(&bsctx.base) != XRT_SUCCESS) {
						errors.fetch_add(1, std::memory_order_relaxed);
					}

					worker_iters[w].fetch_add(1, std::memory_order_release);
				}
				worker_done[w].store(true, std::memory_order_release);
			});
		}

		for (int w = 0; w < kNumWorkers; w++) {
			while (worker_iters[w].load(std::memory_order_acquire) < kMinIterations &&
			       !worker_done[w].load(std::memory_order_acquire)) {
				std::this_thread::yield();
			}
		}

		b_system_context_fini(&bsctx);

		CHECK(errors.load() == 0);
		int expected_torn_down = 0;
		for (int w = 0; w < kNumWorkers; w++) {
			CHECK(worker_iters[w].load() >= kMinIterations);
			if (worker_present[w].load()) {
				expected_torn_down++;
				CHECK(worker_nodes[w].break_apart_calls.load() == 1);
				CHECK(worker_nodes[w].destroy_calls.load() == 1);
			} else {
				CHECK(worker_nodes[w].break_apart_calls.load() == 0);
				CHECK(worker_nodes[w].destroy_calls.load() == 0);
			}
		}

		CHECK(log.break_apart_count.load() == expected_torn_down);
		CHECK(log.destroy_count.load() == expected_torn_down);
	}
}
