# Hotplug and System Lifecycle {#hotplug}

<!--
Copyright 2026, NVIDIA CORPORATION.
SPDX-License-Identifier: BSL-1.0
-->

[TOC]

## System Ownership

Creating an XR system via `xrt_instance_create_system()` returns an
@ref xrt_system along with borrowed pointers to its sibling interfaces:

* @ref xrt_system_devices
* @ref xrt_space_overseer
* @ref xrt_system_compositor (optional)

Other internal components, such as a future `xrt_device_overseer` or USB hotplug
watchers, live alongside them without being exposed to state trackers.

@ref xrt_system owns all of these components. They do not have individual
`destroy` callbacks because they reference one another (the compositor reads
poses from devices, the space overseer tracks devices and sends events through
@ref xrt_system) and dynamic components may not be visible to state trackers at
all. Teardown therefore has a single entry point: destroy all sessions and any
@ref xrt_app_system first, clear the borrowed pointers, and call
`xrt_system_destroy()` once.

## Two-Phase Teardown

System-owned components embed an @ref xrt_system_node and register it with the
system's @ref xrt_system_context (implemented by @ref b_system_context and
embedded in @ref b_system and `ipc_client_system`). The context is internal to
the system implementation and is never exposed to state trackers or over IPC.

When `xrt_system_destroy()` runs, `b_system_context_fini()` tears down all
registered nodes in reverse registration order (LIFO) in two phases:

1. `break_apart` (required, LIFO): Stop active threads, producers, and
   callbacks while every sibling is still alive. Passive, thread-safe APIs must
   stay callable until phase 2, because other nodes may still call them while
   winding down. Dynamic device nodes also detach from siblings here (for
   example `xrt_space_overseer_remove_device()`), since LIFO order destroys them
   before startup nodes like the space overseer or compositor. Nodes with
   nothing to stop provide a no-op callback.
2. `destroy` (required, LIFO): Runs after every node has finished `break_apart`,
   so no background threads or callbacks are left running. Each node frees its
   resources and memory.

Nodes are tracked externally by the context rather than via intrusive list
pointers on @ref xrt_system_node. Removing a node with
`xrt_system_context_node_remove()` leaves the relative order of the remaining
nodes intact.

## Context Lifecycle

An @ref xrt_system_context moves monotonically through three states: `RUNNING`,
`DRAINING`, and `BREAKING_APART`.

@mermaid_diagram{system_context_lifecycle}

## Change Sections

Adding or removing nodes at runtime happens inside a change section, bracketed
by `xrt_system_context_change_enter()` and
`xrt_system_context_change_leave()`. Callers such as hotplug watchers enter a
change section before creating or removing components, so work is skipped once
teardown starts. Driver create functions may assume a change section is held by
their caller (or effectively held during initial system creation). `break_apart`
and `destroy` callbacks must not add or remove nodes.

```c
bool entered = false;
xrt_result_t xret = xrt_system_context_change_enter(xsctx, &entered);
U_LOG_CHK_AND_RET(log_level, xret, "xrt_system_context_change_enter");
if (!entered) {
	// Teardown has started; do not call change_leave.
	return XRT_SUCCESS;
}

// Driver create assumes the change section is held and registers its node.
xret = my_device_create(xsctx, &md);

xrt_system_context_change_leave(xsctx);

return xret;
```

When `entered` is false, teardown has already begun and `change_leave()` must
not be called. On an unplug, leave the node registered and let system teardown
destroy it; its `break_apart` and `destroy` callbacks therefore need to tolerate
the hardware already being gone. In the rare case where work was prepared before
entering the change section, discard it. After a successful remove, the caller
owns the node again and tears it down after leaving the change section.

A few constraints to keep in mind:

* Keep change sections bounded. `b_system_context_fini()` waits in `DRAINING`
  until all active sections finish. Device init taking a few seconds is fine;
  long waits (minutes), unbounded waits, or thread joins will stall or deadlock
  shutdown.
* Do not nest `change_enter()` on the same thread. An inner call can see
  `DRAINING` and return `entered = false` while the outer section is still
  active. Most drivers do not need to worry about this since their caller holds
  the section.
* `node_add` and `node_remove` are allowed during `DRAINING` so in-flight
  sections can finish cleanly, but calling them in `BREAKING_APART` is a
  contract violation (asserts in debug builds, returns
  @ref XRT_ERROR_SYSTEM_CONTEXT_TEARING_DOWN in `NDEBUG` builds).

## Frame Contexts

Usually an @ref xrt_frame_context is owned by a component inside the system,
such as @ref b_system_devices, and has a shorter lifetime than the
@ref xrt_system_context.

An @ref xrt_frame_context can also be created before the system, for example to
keep a camera running across system restarts, and connected into the system's
frame contexts using @ref b_sink_bridge.

As a temporary legacy exception, @ref xrt_prober owns an @ref xrt_frame_context
inside its @ref xrt_tracking_factory. It lives as long as the @ref xrt_instance
and outlives the @ref xrt_system, so anything started there keeps running until
the instance is destroyed. Only older drivers using `xrt_prober_select()` touch
it; modern builders put their frame graphs in @ref b_system_devices instead.
