// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Header for glue classes to wrap xrt system node interfaces.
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
 * CRTP glue wrapper for @ref xrt_system_node. Relies on standard layout to
 * recover the derived object from the C struct, and has some requirements and
 * limitations because of that. See @ref cpp-glue-wrappers for the guide and
 * conventions for these wrappers.
 *
 * `T` provides a `breakApart()` method and a static
 * `destroySystemNode(struct xrt_system_node *)` method, which are called by the
 * @ref xrt_system_context the node is added to.
 */
template <class T> class SystemNodeBase : public xrt::auxiliary::util::Pinned
{
public: // Methods
	SystemNodeBase() noexcept
	{
		static_assert(std::is_standard_layout_v<SystemNodeBase>,
		              "glue base must be standard layout for pointer recovery");
		static_assert(is_non_virtual_base_v<SystemNodeBase, T>,
		              "glue base must be a non-virtual base of T for pointer recovery");

		auto &node = *getSystemNode();

		node.break_apart = breakApartWrap;
		node.destroy = destroySystemNodeWrap;
	}

	~SystemNodeBase() noexcept = default;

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
	fromSystemNode(const xrt_system_node *node) noexcept
	{
		return &(reinterpret_cast<const SystemNodeBase *>(node)->derived());
	}

	static T *
	fromSystemNode(xrt_system_node *node) noexcept
	{
		return &(reinterpret_cast<SystemNodeBase *>(node)->derived());
	}

	const xrt_system_node *
	getSystemNode() const noexcept
	{
		return &mSystemNode;
	}

	xrt_system_node *
	getSystemNode() noexcept
	{
		return &mSystemNode;
	}


private: // Members
	/*!
	 * Wrapped @ref xrt_system_node. Must be the first data member: a pointer
	 * to it is then interconvertible with a pointer to this standard-layout
	 * base, which lets the glue cast a C pointer back to the derived C++
	 * class. See @ref cpp-glue-wrappers.
	 */
	xrt_system_node mSystemNode = {};


private: // Functions
// Not `->derived()`, that is ambiguous when T has more than one glue base.
#define GET(node) (*fromSystemNode(node))

	static void
	breakApartWrap(struct xrt_system_node *node) noexcept
	try {
		GET(node).breakApart();
	}
	G_CATCH_GUARDS_VOID

	static void
	destroySystemNodeWrap(struct xrt_system_node *node) noexcept
	try {
		T::destroySystemNode(node);
	}
	G_CATCH_GUARDS_VOID

#undef GET
};

} // namespace xrt::util
