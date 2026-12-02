#include <userver/concurrent/async_event_source.hpp>

#include <userver/utils/assert.hpp>

USERVER_NAMESPACE_BEGIN

namespace concurrent {

FunctionId::FunctionId(void* ptr, const std::type_info& type)
    : ptr_(ptr),
      type_(&type)
{
    UASSERT(ptr);
}

FunctionId::operator bool() const { return ptr_ != nullptr; }

bool FunctionId::operator==(const FunctionId& other) const { return ptr_ == other.ptr_ && *type_ == *other.type_; }

std::size_t FunctionId::Hash::operator()(FunctionId id) const noexcept { return std::hash<void*>{}(id.ptr_); }

}  // namespace concurrent

USERVER_NAMESPACE_END
