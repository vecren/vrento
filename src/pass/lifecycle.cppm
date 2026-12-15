export module vrento:pass.lifecycle;
export import :preparation;
import :frame_graph.types;
import rstd;

using namespace rstd::prelude;
using rstd::sync::Arc;

export namespace vrento::pass
{
template<class B>
struct Pass;

template<class B>
using PassResult = Result<Preparation<Arc<dyn<Pass<B>>>>, typename B::Error>;

template<class B>
struct Pass {
    using Trait                  = Pass;
    static constexpr bool direct = false;
    template<class Self, class = void>
    struct Api {
        using Trait = Pass;
        auto Prepare(const typename B::PrepareContext& context) const -> PassResult<B> {
            return rstd::trait_call<0>(this, context);
        }
        auto Record(typename B::RecordContext& context) const -> Result<empty, typename B::Error> {
            return rstd::trait_call<1>(this, context);
        }
    };
    template<class T>
    using Funcs = TraitFuncs<&T::Prepare, &T::Record>;
};

template<class B>
struct PassFactory {
    using Trait                  = PassFactory;
    static constexpr bool direct = false;
    template<class Self, class = void>
    struct Api {
        using Trait = PassFactory;
        auto Type() const -> rstd::any::TypeId { return rstd::trait_call<0>(this); }
        auto PassType() const -> rstd::any::TypeId { return rstd::trait_call<2>(this); }
        auto Compile(const typename B::Input& desc, const typename B::ExecutionInfo& info,
                     const typename B::CompileContext& context) const -> PassResult<B> {
            return rstd::trait_call<1>(this, desc, info, context);
        }
    };
    template<class T>
    using Funcs = TraitFuncs<&T::Type, &T::Compile, &T::PassType>;
};

template<class B, class Desc, class Factory>
class TypedPassFactory {
    rstd::sync::Mutex<Factory> factory_;

public:
    TypedPassFactory() = default;
    explicit TypedPassFactory(Factory factory): factory_(rstd::move(factory)) {}
    TypedPassFactory(TypedPassFactory&& other)
        : factory_(rstd::move(*other.factory_.lock().unwrap())) {}

    auto Type() const -> rstd::any::TypeId { return rstd::any::TypeId::of<Desc>(); }
    auto PassType() const -> rstd::any::TypeId {
        return rstd::any::TypeId::of<typename Factory::Pass>();
    }
    auto Compile(const typename B::Input& desc, const typename B::ExecutionInfo& info,
                 const typename B::CompileContext& context) const -> PassResult<B> {
        auto value = desc.template get<Desc>();
        if (! value) return Err(B::schema(info.id));
        auto factory = factory_.lock().unwrap();
        return factory->Compile(**value, info, context);
    }
};

template<class B>
class FactoryRegistry {
    using Factory = Arc<dyn<PassFactory<B>>>;
    struct Entry {
        rstd::any::TypeId type;
        Factory           factory;
    };
    Vec<Entry> entries_;

public:
    auto bind(Factory factory) -> Result<empty, typename B::Error> {
        const auto type = factory->Type();
        for (const auto& entry : entries_)
            if (entry.type == type) return Err(B::schema({}));
        entries_.push({ type, rstd::move(factory) });
        return Ok(empty {});
    }
    auto lookup(rstd::any::TypeId type) const -> Option<Factory> {
        for (const auto& entry : entries_)
            if (entry.type == type) return Some(entry.factory.clone());
        return None();
    }
    auto compile(const typename B::Input& desc, const typename B::ExecutionInfo& info,
                 const typename B::CompileContext& context) const -> PassResult<B> {
        auto factory = lookup(desc.type());
        if (! factory) return Err(B::schema(info.id));
        return compile(*factory, desc, info, context);
    }
    static auto compile(const Factory& factory, const typename B::Input& desc,
                        const typename B::ExecutionInfo&  info,
                        const typename B::CompileContext& context) -> PassResult<B> {
        auto result = factory->Compile(desc, info, context);
        if (result.is_err() || ! result->ready()) return result;
        auto completed = result->take_ready();
        if (completed.as_ptr().as_ptr().as_ref().concrete_type_id() != factory->PassType())
            return Err(B::schema(info.id));
        return Ok(rstd::move(completed));
    }
};

template<class B, class T>
auto try_pass(ref<dyn<Pass<B>>> value) -> Option<ref<T>> {
    if (value.concrete_type_id() != rstd::any::TypeId::of<T>()) return None();
    return Some(ref<T>::from_raw_parts(static_cast<const T*>(value.as_raw_ptr())));
}

template<class B, class T>
struct BoundPass {
    Arc<dyn<Pass<B>>>          pass;
    Arc<typename T::FrameData> data;

    auto Prepare(const typename B::PrepareContext& context) const -> PassResult<B> {
        auto concrete = try_pass<B, T>(pass.as_ptr().as_ptr().as_ref());
        if (! concrete) return Err(B::schema({}));
        return (*concrete)->Instantiate(context, data.clone());
    }
};

template<class B, class T>
auto bind_frame(const Arc<dyn<Pass<B>>>& pass, fg::PassId id, typename T::FrameData data)
    -> Result<Arc<dyn<Pass<B>>>, typename B::Error> {
    if (! try_pass<B, T>(pass.as_ptr().as_ptr().as_ref())) return Err(B::schema(id));
    return Ok(Arc<dyn<Pass<B>>>::make(
        BoundPass<B, T> { pass.clone(), Arc<typename T::FrameData>::make(rstd::move(data)) }));
}

// Several compilations may share the same concrete pass.
struct BindingOwner {};

template<class B>
class FrameBinding {
    using Native = Arc<dyn<Pass<B>>>;
    Arc<BindingOwner> owner_;
    usize             slot_;
    fg::PassId        id_;
    fg::Serial        revision_;
    Native            pass_, binding_;

    FrameBinding(Arc<BindingOwner> owner, usize slot, fg::PassId id, fg::Serial revision,
                 Native pass, Native binding)
        : owner_(rstd::move(owner)),
          slot_(slot),
          id_(id),
          revision_(revision),
          pass_(rstd::move(pass)),
          binding_(rstd::move(binding)) {}

public:
    template<class T>
    static auto create(const Arc<BindingOwner>& owner, usize slot, fg::PassId id,
                       fg::Serial revision, const Native& pass, typename T::FrameData input)
        -> Result<FrameBinding, typename B::Error> {
        auto binding = bind_frame<B, T>(pass, id, rstd::move(input));
        if (binding.is_err()) return Err(binding.unwrap_err());
        return Ok(FrameBinding(owner.clone(), slot, id, revision, pass.clone(), binding.unwrap()));
    }
    auto id() const -> fg::PassId { return id_; }
    auto revision() const -> fg::Serial { return revision_; }
    auto slot() const -> usize { return slot_; }
    auto selected() const -> const Native& { return binding_; }
    auto matches(const Arc<BindingOwner>& owner, usize slot, fg::PassId id, fg::Serial revision,
                 const Native& pass) const -> bool {
        return Arc<BindingOwner>::ptr_eq(owner_, owner) && slot_ == slot && id_ == id &&
               revision_ == revision && Native::ptr_eq(pass_, pass);
    }
    auto clone() const -> FrameBinding {
        return { owner_.clone(), slot_, id_, revision_, pass_.clone(), binding_.clone() };
    }
};
} // namespace vrento::pass

export namespace rstd
{
template<class B, class T>
struct PassImplementation : ImplBase<T> {
    auto Prepare(const typename B::PrepareContext& context) const -> vrento::pass::PassResult<B> {
        if constexpr (requires { this->self().Prepare(context); })
            return this->self().Prepare(context);
        else if constexpr (requires { this->self().Instantiate(context); })
            return this->self().Instantiate(context);
        else
            return Err(B::prepare_error());
    }
    auto Record(typename B::RecordContext& context) const -> Result<empty, typename B::Error> {
        if constexpr (requires { this->self().Record(context); })
            return this->self().Record(context);
        else
            return Err(B::record_error());
    }
};

template<class B, class T>
    requires(
        requires(const T& value, typename B::RecordContext& ctx) { value.Record(ctx); } ||
        requires(const T& value, const typename B::PrepareContext& ctx) { value.Prepare(ctx); } ||
        requires(const T& value, const typename B::PrepareContext& ctx) {
            value.Instantiate(ctx);
        } || requires { typename T::FrameData; })
struct Impl<vrento::pass::Pass<B>, T> : PassImplementation<B, T> {};

template<class B, class Desc, class Factory>
struct Impl<vrento::pass::PassFactory<B>, vrento::pass::TypedPassFactory<B, Desc, Factory>>
    : ImplBase<vrento::pass::TypedPassFactory<B, Desc, Factory>> {
    auto Type() const -> any::TypeId { return this->self().Type(); }
    auto PassType() const -> any::TypeId { return this->self().PassType(); }
    auto Compile(const typename B::Input& desc, const typename B::ExecutionInfo& info,
                 const typename B::CompileContext& context) const -> vrento::pass::PassResult<B> {
        return this->self().Compile(desc, info, context);
    }
};
} // namespace rstd
