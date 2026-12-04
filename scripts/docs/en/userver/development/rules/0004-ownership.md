# Make ownership clear and avoid unnecessary copies

Use values or `std::unique_ptr` for owned objects, and `std::shared_ptr` only when
shared ownership is required. For every added `std::shared_ptr`, verify that more than
one owner must extend the object's lifetime; otherwise request a value or
`std::unique_ptr`. For borrowed objects, use references when their lifetime is guaranteed.

For clients provided by component dependencies, a reference is usually sufficient,
including as a member: the component system guarantees that these clients outlive
the component using them. See
@ref clients_from_components_lifetime "References from components and lifetime of clients".

At copy-producing ownership transfers in added or changed code, check whether
moving at the source's last use avoids a nontrivial copy without changing behavior.
Inspect the type, constness, selected overload, and callee's ownership contract;
an lvalue alone does not prove a copy.

Verify that the source is no longer needed on all affected paths, including
aliases, captures, cleanup, and exception handling. Do not suggest moving borrowed
values, values still needed by their owner, scalars, const sources that would
still be copied, or arguments to borrowing calls. Do not wrap returned locals in
`std::move` when that prevents copy elision. Identify the actual copy and explain
why the final use can transfer ownership without changing the contract.

