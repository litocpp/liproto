export module liproto:message;
export import :wire;

using namespace rstd::prelude;
using ::alloc::vec::Vec;

export namespace liproto
{
struct Message {};

template<typename T>
auto merge_fields(T& value, Reader& reader) -> Result<empty, Error> {
    auto valid = reader.validate();
    if (valid.is_err()) return valid;
    while (! reader.empty()) {
        auto key = reader.key();
        if (key.is_err()) return Err(key.unwrap_err());
        if (key->wire == WireType::EndGroup)
            return Err(reader.error(ErrorKind::UnexpectedEndGroup, key->number));
        auto result = rstd::Impl<Message, T>::merge_field(value, *key, reader);
        if (result.is_err()) {
            auto error = result.unwrap_err();
            if (error.field == u32()) error.field = key->number;
            return Err(error);
        }
    }
    return Ok(empty {});
}

template<typename T>
auto merge_in(T&                             value,
              slice<u8>                      bytes,
              ::alloc::sync::SharedAllocator allocator,
              DecodeOptions                  options = {}) -> Result<empty, Error> {
    DecodeContext context(options, rstd::move(allocator));
    Reader        reader(bytes, context);
    return merge_fields(value, reader);
}

template<typename T>
auto merge(T& value, slice<u8> bytes, DecodeOptions options = {}) -> Result<empty, Error> {
    return merge_in(value, bytes, {}, options);
}

/// Uses the supplied allocator for heap storage of allocator-aware fields.
template<typename T>
auto decode_in(slice<u8>                      bytes,
               ::alloc::sync::SharedAllocator allocator,
               DecodeOptions                  options = {}) -> Result<T, Error> {
    T    value {};
    auto result = merge_in(value, bytes, rstd::move(allocator), options);
    if (result.is_err()) return Err(result.unwrap_err());
    return Ok<T, Error>(rstd::move(value));
}

template<typename T>
auto decode(slice<u8> bytes, DecodeOptions options = {}) -> Result<T, Error> {
    return decode_in<T>(bytes, {}, options);
}

template<typename T>
auto merge_message(T& value, Reader& parent) -> Result<empty, Error> {
    auto bytes = parent.bytes();
    if (bytes.is_err()) return Err(bytes.unwrap_err());
    if (parent.depth() >= parent.context().options.max_depth)
        return Err(parent.error(ErrorKind::DepthLimit));
    Reader child(*bytes, parent.context(), parent.offset() - bytes->len(), parent.depth() + 1);
    return merge_fields(value, child);
}

template<typename Box>
auto read_boxed_message(Reader& reader) -> Result<Box, Error> {
    using A      = rstd::mtp::rm_cvf<decltype(rstd::declval<const Box&>().allocator())>;
    auto message = Box::try_make_in(decode_allocator<A>(reader.context()));
    if (message.is_err()) return Err(reader.error(ErrorKind::AllocationFailed));
    auto result = merge_message(**message, reader);
    if (result.is_err()) return Err(result.unwrap_err());
    return Ok<Box, Error>(message.unwrap_unchecked());
}

template<typename T, typename A>
auto read_message_field(Option<::alloc::boxed::Box<T, A>>& value, FieldKey key, Reader& reader)
    -> Result<empty, Error> {
    if (key.wire != WireType::Bytes) return Err(reader.error(ErrorKind::WrongWire, key.number));
    if (value.is_some()) return merge_message(**value, reader);
    auto message = read_boxed_message<::alloc::boxed::Box<T, A>>(reader);
    if (message.is_err()) return Err(message.unwrap_err());
    value = Some(message.unwrap_unchecked());
    return Ok(empty {});
}

template<typename T, typename BoxAlloc, typename VecAlloc>
auto read_message_field(Vec<::alloc::boxed::Box<T, BoxAlloc>, VecAlloc>& value,
                        FieldKey                                         key,
                        Reader& reader) -> Result<empty, Error> {
    if (key.wire != WireType::Bytes) return Err(reader.error(ErrorKind::WrongWire, key.number));
    auto message = read_boxed_message<::alloc::boxed::Box<T, BoxAlloc>>(reader);
    if (message.is_err()) return Err(message.unwrap_err());
    return push_decoded(value, message.unwrap_unchecked(), reader);
}

template<typename T>
auto encoded_len(const T& value) -> Result<usize, Error> {
    Writer counter(usize(~rstd::size_t(0)));
    auto   result = rstd::Impl<Message, T>::encode_fields(value, counter);
    if (result.is_err()) return Err(Error { ErrorKind::SizeOverflow, counter.written() });
    return Ok(counter.written());
}

template<typename T>
auto encode(const T& value, Writer& writer) -> Result<empty, Error> {
    auto length = encoded_len(value);
    if (length.is_err()) return Err(length.unwrap_err());
    if (*length > writer.available()) return Err(Error { ErrorKind::Capacity, writer.written() });
    return rstd::Impl<Message, T>::encode_fields(value, writer);
}

template<typename T>
auto encode_to_vec(const T& value, usize limit = usize(64 * 1024 * 1024))
    -> Result<Vec<u8>, Error> {
    auto   bytes = Vec<u8>::make();
    Writer writer(bytes, limit);
    auto   result = encode(value, writer);
    if (result.is_err()) return Err(result.unwrap_err());
    return Ok(rstd::move(bytes));
}

template<typename T, typename A>
auto encode_to_vec_in(const T& value, A allocator, usize limit = usize(64 * 1024 * 1024))
    -> Result<Vec<u8, A>, Error> {
    auto length = encoded_len(value);
    if (length.is_err()) return Err(length.unwrap_err());
    if (*length > limit) return Err(Error { ErrorKind::Capacity });
    auto bytes = Vec<u8, A>::try_with_capacity_in(*length, rstd::move(allocator));
    if (bytes.is_err()) return Err(Error { ErrorKind::AllocationFailed });
    bytes->resize(*length, u8());
    Writer writer(bytes->deref_mut());
    auto   result = rstd::Impl<Message, T>::encode_fields(value, writer);
    if (result.is_err()) return Err(result.unwrap_err());
    return Ok(rstd::move(bytes).unwrap());
}

template<typename T>
auto encode_message(const T& value, Writer& writer) -> Result<empty, Error> {
    auto length = encoded_len(value);
    if (length.is_err()) return Err(length.unwrap_err());
    auto prefix = varint_len(u64(length->to_primitive()));
    if (prefix > writer.available() || *length > writer.available() - prefix)
        return Err(Error { ErrorKind::Capacity, writer.written() });
    auto result = writer.varint(u64(length->to_primitive()));
    if (result.is_err()) return result;
    return rstd::Impl<Message, T>::encode_fields(value, writer);
}

template<typename T>
auto decode_length_delimited(Reader& reader) -> Result<T, Error> {
    T    value {};
    auto result = merge_message(value, reader);
    if (result.is_err()) return Err(result.unwrap_err());
    return Ok<T, Error>(rstd::move(value));
}
} // namespace liproto
