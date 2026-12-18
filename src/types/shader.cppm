export module vrento:types.shader;
import rstd;

using namespace rstd::prelude;
using rstd::sync::Arc;

export namespace vrento
{

template<decltype(sizeof(0)) N>
struct SpirvCode {
    unsigned words[N];
};

template<decltype(sizeof(0)) N>
consteval auto decode_spirv(const unsigned char (&bytes)[N]) {
    static_assert(sizeof(unsigned) == 4);
    static_assert(N >= 20 && N % 4 == 0);
    SpirvCode<N / 4> result {};
    for (decltype(N) i = 0; i < N / 4; ++i) {
        result.words[i] = static_cast<unsigned>(bytes[i * 4]) |
                          (static_cast<unsigned>(bytes[i * 4 + 1]) << 8) |
                          (static_cast<unsigned>(bytes[i * 4 + 2]) << 16) |
                          (static_cast<unsigned>(bytes[i * 4 + 3]) << 24);
    }
    return result;
}

class ShaderCode {
    static auto HashWords(slice<rstd::uint32_t> words) -> u64 {
        rstd::hash::DefaultHasher state;
        rstd::hash::hash_into(words.len().to_primitive(), state);
        for (auto word : words) rstd::hash::hash_into(word, state);
        return state.finish();
    }

    using Words = Vec<rstd::uint32_t, ref<dyn<rstd::alloc::Allocator>>>;
    Option<Arc<Words>> words_;
    u64                content_hash_ {};

    template<class Allocator>
    static auto OwnWords(Vec<rstd::uint32_t, Allocator> words) -> ShaderCode {
        if (words.is_empty()) return ShaderCode {};
        return from_shared(rstd::move(words).into_arc());
    }

public:
    ShaderCode() = default;

    static auto from_shared(Arc<Words> words) -> ShaderCode {
        ShaderCode result;
        if (words && ! words->is_empty()) {
            result.content_hash_ = HashWords(words->as_slice());
            result.words_        = Some(rstd::move(words));
        }
        return result;
    }

    static auto from(Vec<rstd::uint32_t> words) -> ShaderCode {
        return OwnWords(rstd::move(words));
    }
    static auto from(slice<rstd::uint32_t> words) -> ShaderCode {
        return from(Vec<rstd::uint32_t>::from(words));
    }
    static auto from_in(slice<rstd::uint32_t> words, rstd::alloc::SharedAllocator allocator)
        -> ShaderCode {
        auto owned = Vec<rstd::uint32_t, rstd::alloc::SharedAllocator>::with_capacity_in(
            words.len(), rstd::move(allocator));
        owned.extend_from_slice(words);
        return OwnWords(rstd::move(owned));
    }
    auto as_slice() const -> slice<rstd::uint32_t> {
        return words_ ? (*words_)->as_slice() : slice<rstd::uint32_t> {};
    }
    auto len() const -> usize { return as_slice().len(); }
    auto capacity() const -> usize { return words_ ? (*words_)->capacity() : usize(); }
    auto content_hash() const -> u64 {
        if (words_) return content_hash_;
        static const auto empty_hash = HashWords({});
        return empty_hash;
    }
    auto is_empty() const -> bool { return len() == usize(); }
    auto data() const -> const rstd::uint32_t* { return as_slice().as_raw_ptr(); }
    auto begin() const -> const rstd::uint32_t* { return data(); }
    auto end() const -> const rstd::uint32_t* {
        return is_empty() ? data() : data() + len().to_primitive();
    }
    auto operator[](usize index) const -> const rstd::uint32_t& { return as_slice()[index]; }
    auto clone() const -> ShaderCode {
        ShaderCode result;
        if (words_) result.words_ = Some(words_->clone());
        result.content_hash_ = content_hash_;
        return result;
    }
    void clone_from(const ShaderCode& other) { *this = other.clone(); }

    friend bool operator==(const ShaderCode& lhs, const ShaderCode& rhs) {
        if (lhs.data() == rhs.data()) return true;
        if (lhs.len() != rhs.len()) return false;
        return rstd::mem::memcmp(
                   lhs.data(), rhs.data(), lhs.len() * usize(sizeof(rstd::uint32_t))) == 0;
    }
};

enum class ShaderType
{
    VERTEX,
    GEOMETRY,
    FRAGMENT
};
enum class ShaderScalarKind
{
    Unknown,
    Float,
    SignedInteger,
    UnsignedInteger,
    Boolean
};
enum class ShaderMatrixMajor
{
    None,
    Row,
    Column
};
enum class ShaderMatrixConvention
{
    ColumnVector,
    RowVector
};
enum class ShaderMatrixAbi
{
    NativeSpirv,
    Hlsl
};

} // namespace vrento
