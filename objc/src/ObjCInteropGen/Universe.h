// Copyright (c) Huawei Technologies Co., Ltd. 2025. All rights reserved.
// This source file is part of the Cangjie project, licensed under Apache-2.0
// with Runtime Library Exception.
//
// See https://cangjie-lang.cn/pages/LICENSE for license information.

#pragma once
#ifndef UNIVERSE_H
#define UNIVERSE_H

#include <deque>
#include <unordered_map>

#include "Symbol.h"

namespace objcgen {

constexpr size_t bit_width_8 = 8;
constexpr size_t bit_width_16 = 16;
constexpr size_t bit_width_32 = 32;
constexpr size_t bit_width_64 = 64;

enum class TypeNamespace : std::uint8_t {
    Primary,

    // In Objective-C, protocols and interfaces can have same names.  In the output
    // Cangjie code we will resolve the conflicts by adding the `Protocol` suffix to
    // protocol names when printing.
    Protocols,

    // These are built-in Cangjie type names, which are keywords.  If an Objective-C
    // symbol name conflicts with one of them, the conflict will be resolved by
    // enclosing the name in the `` ticks when printing.
    Keywords,

    // In the C language, type symbols tagged with struct/union/enum can share names
    // with non-tagged symbols.
    Tagged,

    Max = Tagged,
};

constexpr std::uint8_t TYPE_NAMESPACE_COUNT = static_cast<std::uint8_t>(TypeNamespace::Max) + 1;

struct TypeOrderElement {
    friend bool operator==(const TypeOrderElement& el1, const TypeOrderElement& el2) noexcept
    {
        return el1.name == el2.name && el1.ns == el2.ns;
    }

    TypeNamespace ns;
    std::string_view name;
};

using type_order_t = std::vector<TypeOrderElement>;

template <bool constant> class UniverseNamedTypeIterator final {
    using Iterator = std::conditional_t<constant, type_order_t::const_iterator, type_order_t::iterator>;
    using Value = std::conditional_t<constant, const NamedTypeSymbol, NamedTypeSymbol>;

public:
    explicit UniverseNamedTypeIterator(Iterator it) noexcept : it_(it)
    {
    }

    [[nodiscard]] Value& operator*() const;

    auto& operator++() noexcept
    {
        ++it_;
        return *this;
    }

    [[nodiscard]] friend bool operator!=(
        const UniverseNamedTypeIterator& it1, const UniverseNamedTypeIterator& it2) noexcept
    {
        return it1.it_ != it2.it_;
    }

private:
    Iterator it_;
};

class TopLevel final {
public:
    [[nodiscard]] auto members() const noexcept
    {
        return ConstCollection(members_);
    }

    [[nodiscard]] auto members() noexcept
    {
        return Collection(members_);
    }

    [[nodiscard]] NonTypeSymbol& add_function(std::string name, const Location& location, Type return_type,
        std::vector<ParameterSymbol> parameters, Modifiers modifiers);

    const NonTypeSymbol* find_function(std::string_view name) const noexcept;

private:
    struct Comparator {
        using is_transparent = void;

        bool operator()(const NonTypeSymbol* symbol1, const NonTypeSymbol* symbol2) const noexcept;

        bool operator()(std::string_view name, const NonTypeSymbol* symbol) const noexcept;

        bool operator()(const NonTypeSymbol* symbol, std::string_view name) const noexcept;
    };

    std::deque<NonTypeSymbol> members_;
    std::multiset<NonTypeSymbol*, Comparator> member_set_;
};

class Universe final : NonCopyable {
    using type_map_t = std::unordered_map<std::string_view, NamedTypeSymbol*>;

    template <bool constant> friend class UniverseNamedTypeIterator;

    struct Private {};

    [[nodiscard]] static std::optional<Universe>& get_optional() noexcept;

    [[nodiscard]] type_map_t& types_map(const TypeNamespace index) noexcept
    {
        return types_[static_cast<std::uint8_t>(index)];
    }

    [[nodiscard]] const type_map_t& types_map(const TypeNamespace index) const noexcept
    {
        return types_[static_cast<std::uint8_t>(index)];
    }

    void register_type(NamedTypeSymbol& symbol);

    // CHAR_BIT for the current target
    const size_t char_width_;

    TopLevel top_level_;

    type_map_t types_[TYPE_NAMESPACE_COUNT];
    type_order_t type_order_;

    PrimitiveTypeSymbol unit_;
    PrimitiveTypeSymbol bool_;
    PrimitiveTypeSymbol int8_;
    PrimitiveTypeSymbol int16_;
    PrimitiveTypeSymbol int32_;
    PrimitiveTypeSymbol int64_;
    PrimitiveTypeSymbol uint8_;
    PrimitiveTypeSymbol uint16_;
    PrimitiveTypeSymbol uint32_;
    PrimitiveTypeSymbol uint64_;
    PrimitiveTypeSymbol float32_;
    PrimitiveTypeSymbol float64_;
    TypeDeclarationSymbol class_;
    TypeDeclarationSymbol id_;
    TypeDeclarationSymbol sel_;
    BuiltInTypeSymbol pointer_;
    BuiltInTypeSymbol func_;
    BuiltInTypeSymbol block_;
    BuiltInTypeSymbol varray_;

public:
    Universe(size_t char_width, size_t bool_width, Private);

    [[nodiscard]] static bool created() noexcept;

    static void create(size_t char_width, size_t bool_width);

    [[nodiscard]] static Universe& get();

    NonTypeSymbol& register_top_level_function(std::string name, const Location& location, Type return_type,
        std::vector<ParameterSymbol> parameters, Modifiers modifiers);

    template <class S, class... Args> S& register_type(Args&&... args)
    {
        S* symbol = new S(std::forward<Args>(args)...);
        register_type(*symbol);
        return *symbol;
    }

    [[nodiscard]] PrimitiveTypeSymbol& unit() noexcept
    {
        return unit_;
    }

    [[nodiscard]] PrimitiveTypeSymbol& boolean() noexcept
    {
        return bool_;
    }

    [[nodiscard]] PrimitiveTypeSymbol& int8() noexcept
    {
        return int8_;
    }

    [[nodiscard]] PrimitiveTypeSymbol& int16() noexcept
    {
        return int16_;
    }

    [[nodiscard]] PrimitiveTypeSymbol& int32() noexcept
    {
        return int32_;
    }

    [[nodiscard]] PrimitiveTypeSymbol& int64() noexcept
    {
        return int64_;
    }

    [[nodiscard]] PrimitiveTypeSymbol& uint8() noexcept
    {
        return uint8_;
    }

    [[nodiscard]] PrimitiveTypeSymbol& uint16() noexcept
    {
        return uint16_;
    }

    [[nodiscard]] PrimitiveTypeSymbol& uint32() noexcept
    {
        return uint32_;
    }

    [[nodiscard]] PrimitiveTypeSymbol& uint64() noexcept
    {
        return uint64_;
    }

    [[nodiscard]] PrimitiveTypeSymbol& float32() noexcept
    {
        return float32_;
    }

    [[nodiscard]] PrimitiveTypeSymbol& float64() noexcept
    {
        return float64_;
    }

    [[nodiscard]] TypeDeclarationSymbol& clazz() noexcept
    {
        return class_;
    }

    [[nodiscard]] TypeDeclarationSymbol& id() noexcept
    {
        return id_;
    }

    [[nodiscard]] TypeDeclarationSymbol& sel() noexcept
    {
        return sel_;
    }

    [[nodiscard]] BuiltInTypeSymbol& pointer() noexcept
    {
        return pointer_;
    }

    [[nodiscard]] BuiltInTypeSymbol& func() noexcept
    {
        return func_;
    }

    [[nodiscard]] BuiltInTypeSymbol& block() noexcept
    {
        return block_;
    }

    [[nodiscard]] BuiltInTypeSymbol& varray() noexcept
    {
        return varray_;
    }

    [[nodiscard]] PrimitiveTypeSymbol* get_signed_integer(size_t size) noexcept;

    [[nodiscard]] PrimitiveTypeSymbol* get_unsigned_integer(size_t size) noexcept;

    [[nodiscard]] PrimitiveTypeSymbol* get_float(size_t size) noexcept;

    [[nodiscard]] Type get_unexposed_type(size_t size, UnexposedTypeSymbol::Kind kind) noexcept;

    // Find the registered type symbol by its name and kind.  Return nullptr if no
    // such type has been registered.
    [[nodiscard]] NamedTypeSymbol* type(NamedTypeSymbol::Kind where, std::string_view name) const noexcept;

    // Find the registered type symbol by its name and namespace.  Return nullptr if
    // no such type has been registered.
    [[nodiscard]] NamedTypeSymbol* type(TypeNamespace where, std::string_view name) const;

    // Find a registered type symbol by its name.  Return nullptr if no such type
    // has been registered.
    [[nodiscard]] NamedTypeSymbol* type(std::string_view name) const;

    void rename_type(NamedTypeSymbol& symbol, std::string new_name);

    [[nodiscard]] auto top_level() const noexcept
    {
        return top_level_.members();
    }

    [[nodiscard]] auto top_level() noexcept
    {
        return top_level_.members();
    }

    // Find a global non-type symbol by its name.  Return nullptr if no such symbol
    // has been registered.
    [[nodiscard]] const NonTypeSymbol* global_non_type_symbol(std::string_view name) const noexcept;

    [[nodiscard]] auto types() const noexcept
    {
        using TypeOrder = decltype(type_order_);
        return ConstCollection<const TypeOrder, UniverseNamedTypeIterator<true>>(type_order_);
    }

    [[nodiscard]] auto types() noexcept
    {
        using TypeOrder = decltype(type_order_);
        return Collection<TypeOrder, UniverseNamedTypeIterator<true>, UniverseNamedTypeIterator<false>>(type_order_);
    }
};

template <bool constant>
typename UniverseNamedTypeIterator<constant>::Value& UniverseNamedTypeIterator<constant>::operator*() const
{
    assert(it_ != Universe::get().type_order_.end());
    auto& el = *it_;
    auto* symbol = Universe::get().type(el.ns, el.name);
    assert(symbol);
    return *symbol;
}

} // namespace objcgen

#endif // UNIVERSE_H
