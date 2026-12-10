export module liproto:map;
export import :scalar;
export import :message;
using namespace rstd::prelude;
using ::alloc::string::String;

export namespace liproto
{
template<unsigned Kind, typename M, typename Text = String, typename A = ::alloc::Global>
struct MapValue {
    using Storage = rstd::mtp::cond<Kind == 12, A, Text>;
    using Type    = typename ScalarFor<Kind, Storage>::Type;
    static auto make(Reader&) -> Result<Type, Error> { return Ok(Type {}); }
    static auto read(Type& value, FieldKey key, Reader& reader) -> Result<empty, Error> {
        auto parsed = read_scalar<Kind, Storage>(key, reader);
        if (parsed.is_err()) return Err(parsed.unwrap_err());
        value = rstd::move(*parsed);
        return Ok(empty {});
    }
    static auto write(const Type& value, Writer& writer) -> Result<empty, Error> {
        return write_scalar<Kind, Storage>(u32(2), value, writer);
    }
};
template<typename M, typename Text, typename A>
struct MapValue<11, M, Text, A> {
    using Type = ::alloc::boxed::Box<M, A>;
    static auto make(Reader& reader) -> Result<Type, Error> {
        auto box = Type::try_make_in(decode_allocator<A>(reader.context()));
        if (box.is_err()) return Err(reader.error(ErrorKind::AllocationFailed));
        return Ok(box.unwrap_unchecked());
    }
    static auto read(Type& value, FieldKey key, Reader& reader) -> Result<empty, Error> {
        if (key.wire != WireType::Bytes) return Err(reader.error(ErrorKind::WrongWire));
        return merge_message(*value, reader);
    }
    static auto write(const Type& value, Writer& writer) -> Result<empty, Error> {
        auto key = writer.key({ u32(2), WireType::Bytes });
        if (key.is_err()) return key;
        return encode_message(*value, writer);
    }
};
template<unsigned KeyKind,
         unsigned ValueKind,
         typename M    = empty,
         typename Text = String,
         typename A    = ::alloc::Global>
using Map = ::alloc::collections::BTreeMap<typename ScalarFor<KeyKind, Text>::Type,
                                           typename MapValue<ValueKind, M, Text, A>::Type,
                                           A>;

template<unsigned KeyKind,
         unsigned ValueKind,
         typename M    = empty,
         typename Text = String,
         typename A    = ::alloc::Global>
auto read_map(Map<KeyKind, ValueKind, M, Text, A>& map, FieldKey key, Reader& reader)
    -> Result<empty, Error> {
    if (key.wire != WireType::Bytes) return Err(reader.error(ErrorKind::WrongWire));
    auto bytes = reader.bytes();
    if (bytes.is_err()) return Err(bytes.unwrap_err());
    if (reader.depth() >= reader.context().options.max_depth)
        return Err(reader.error(ErrorKind::DepthLimit));
    Reader entry(*bytes, reader.context(), reader.offset() - bytes->len(), reader.depth() + 1);
    typename ScalarFor<KeyKind, Text>::Type entry_key {};
    auto                                    value = MapValue<ValueKind, M, Text, A>::make(entry);
    if (value.is_err()) return Err(value.unwrap_err());
    while (! entry.empty()) {
        auto field = entry.key();
        if (field.is_err()) return Err(field.unwrap_err());
        if (field->number == u32(1)) {
            auto parsed = read_scalar<KeyKind, Text>(*field, entry);
            if (parsed.is_err()) return Err(parsed.unwrap_err());
            entry_key = rstd::move(*parsed);
        } else {
            auto result = field->number == u32(2)
                              ? MapValue<ValueKind, M, Text, A>::read(*value, *field, entry)
                              : entry.skip(*field);
            if (result.is_err()) return result;
        }
    }
    if constexpr (rstd::mtp::same_as<A, ::alloc::sync::SharedAllocator>) {
        if (map.is_empty())
            map =
                Map<KeyKind, ValueKind, M, Text, A>::make_in(decode_allocator<A>(reader.context()));
    }
    auto result = map.try_insert(rstd::move(entry_key), value.unwrap_unchecked());
    if (result.is_err()) return Err(reader.error(ErrorKind::AllocationFailed));
    return Ok(empty {});
}

template<unsigned KeyKind,
         unsigned ValueKind,
         typename M    = empty,
         typename Text = String,
         typename A    = ::alloc::Global>
auto write_map(u32 number, const Map<KeyKind, ValueKind, M, Text, A>& map, Writer& writer)
    -> Result<empty, Error> {
    for (auto [key, value] : map.iter()) {
        auto emit = [&](Writer& output) -> Result<empty, Error> {
            auto result = write_scalar<KeyKind, Text>(u32(1), *key, output);
            if (result.is_err()) return result;
            return MapValue<ValueKind, M, Text, A>::write(*value, output);
        };
        Writer count(usize(~rstd::size_t(0)));
        auto   result = emit(count);
        if (result.is_err()) return result;
        result = writer.key({ number, WireType::Bytes });
        if (result.is_err()) return result;
        result = writer.varint(u64(count.written().to_primitive()));
        if (result.is_err()) return result;
        result = emit(writer);
        if (result.is_err()) return result;
    }
    return Ok(empty {});
}
} // namespace liproto
