// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Header for glue classes to wrap xrt system context interfaces.
 * @author Jakob Bornecrantz <tbornecrantz@nvidia.com>
 * @ingroup aux_util
 */

#pragma once

#include "xrt/xrt_system_context.h"

#include "util/u_pinned.hpp"

#include "g_catch_guard.hpp"
#include "g_traits.hpp"

#include <type_traits>


namespace xrt::util {

/*!
 * CRTP glue wrapper for @ref xrt_system_context. Relies on standard layout to
 * recover the derived object from the C struct, and has some requirements and
 * limitations because of that. See @ref cpp-glue-wrappers for the guide and
 * conventions for these wrappers.
 *
 * `T` provides `nodeAdd(struct xrt_system_node *)`,
 * `nodeRemove(struct xrt_system_node *)`, `changeEnter(bool *)`, and
 * `changeLeave()`, each returning `xrt_result_t`. Since @ref xrt_system_context
 * has no `destroy` callback, the derived class manages its own lifetime.
 */
template <class T> class SystemContextBase : public xrt::auxiliary::util::Pinned
{
public: // Methods
	SystemContextBase() noexcept
	{
		static_assert(std::is_standard_layout_v<SystemContextBase>,
		              "glue base must be standard layout for pointer recovery");
		static_assert(is_non_virtual_base_v<SystemContextBase, T>,
		              "glue base must be a non-virtual base of T for pointer recovery");

		auto &xsctx = *getSystemContext();

		xsctx.node_add = nodeAddWrap;
		xsctx.node_remove = nodeRemoveWrap;
		xsctx.change_enter = changeEnterWrap;
		xsctx.change_leave = changeLeaveWrap;
	}

	~SystemContextBase() noexcept = default;

	const T &
	derived() const noexcept
	{
		return static_cast<const T &>(*this);
	}

	T &
	derived() noexcept
	{
		return static_cast<T &>(*this);
	}

	static const T *
	fromSystemContext(const xrt_system_context *xsctx) noexcept
	{
		return &(reinterpret_cast<const SystemContextBase *>(xsctx)->derived());
	}

	static T *
	fromSystemContext(xrt_system_context *xsctx) noexcept
	{
		return &(reinterpret_cast<SystemContextBase *>(xsctx)->derived());
	}

	const xrt_system_context *
	getSystemContext() const noexcept
	{
		return &mSystemContext;
	}

	xrt_system_context *
	getSystemContext() noexcept
	{
		return &mSystemContext;
	}


private: // Members
	/*!
	 * Wrapped @ref xrt_system_context. Must be the first data member: a
	 * pointer to it is then interconvertible with a pointer to this
	 * standard-layout base, which lets the glue cast a C pointer back to
	 * the derived C++ class. See @ref cpp-glue-wrappers.
	 */
	xrt_system_context mSystemContext = {};


private: // Functions
// Not `->derived()`, that is ambiguous when T has more than one glue base.
#define GET(xsctx) (*fromSystemContext(xsctx))

	static xrt_result_t
	nodeAddWrap(struct xrt_system_context *xsctx, struct xrt_system_node *node) noexcept
	try {
		return GET(xsctx).nodeAdd(node);
	}
	G_CATCH_GUARDS

	static xrt_result_t
	nodeRemoveWrap(struct xrt_system_context *xsctx, struct xrt_system_node *node) noexcept
	try {
		return GET(xsctx).nodeRemove(node);
	}
	G_CATCH_GUARDS

	static xrt_result_t
	changeEnterWrap(struct xrt_system_context *xsctx, bool *out_entered) noexcept
	try {
		return GET(xsctx).changeEnter(out_entered);
	}
	G_CATCH_GUARDS

	static xrt_result_t
	changeLeaveWrap(struct xrt_system_context *xsctx) noexcept
	try {
		return GET(xsctx).changeLeave();
	}
	G_CATCH_GUARDS

#undef GET
};

} // namespace xrt::util
