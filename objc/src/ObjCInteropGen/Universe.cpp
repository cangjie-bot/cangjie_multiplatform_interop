// Copyright (c) Huawei Technologies Co., Ltd. 2025. All rights reserved.
// This source file is part of the Cangjie project, licensed under Apache-2.0
// with Runtime Library Exception.
//
// See https://cangjie-lang.cn/pages/LICENSE for license information.

#include "Universe.h"

#include <algorithm>

namespace objcgen {

std::optional<Universe>& Universe::get_optional() noexcept
{
    static std::optional<Universe> universe;
    return universe;
}

bool Universe::created() noexcept
{
    return get_optional().has_value();
}

void Universe::create(size_t char_width, size_t bool_width)
{
    assert(!created());
    assert(char_width >= bit_width_8);
    assert(bool_width >= 1);
    get_optional().emplace(char_width, bool_width, Private());
}

Universe& Universe::get()
{
    return *get_optional();
}

NonTypeSymbol& TopLevel::add_function(
    std::string name, Type return_type, std::vector<ParameterSymbol> parameters, Modifiers modifiers)
{
    auto& func = members_.emplace_back(
        std::move(name), NonTypeSymbol::Kind::GlobalFunction, std::move(return_type), std::move(parameters), modifiers);
    member_set_.insert(&func);
    return func;
}

bool TopLevel::Comparator::operator()(const NonTypeSymbol* symbol1, const NonTypeSymbol* symbol2) const noexcept
{
    const auto& name1 = symbol1->name();
    const auto& name2 = symbol2->name();
    return name1 == name2 ? !symbol1->is_overloadable() && symbol2->is_overloadable() : name1 < name2;
}

bool TopLevel::Comparator::operator()(std::string_view name, const NonTypeSymbol* symbol) const noexcept
{
    return name < symbol->name();
}

bool TopLevel::Comparator::operator()(const NonTypeSymbol* symbol, std::string_view name) const noexcept
{
    return symbol->name() < name;
}

const NonTypeSymbol* TopLevel::find_function(std::string_view name) const noexcept
{
    auto [lower_bound, upper_bound] = member_set_.equal_range(name);
    if (lower_bound == upper_bound) {
        return nullptr;
    }
    const auto* func = *lower_bound;
    assert(func->is_global_function());
    assert(func->name() == name);
    return func->is_overloadable() ? nullptr : func;
}

Universe::Universe(size_t char_width, size_t bool_width, Private)
    : char_width_(char_width),
      unit_("Unit", PrimitiveTypeCategory::Unit, 0),

      // 'bool_width' other than 8 is also supported
      bool_("Bool", PrimitiveTypeCategory::Boolean, bool_width),

      int8_("Int8", PrimitiveTypeCategory::SignedInteger, bit_width_8),
      int16_("Int16", PrimitiveTypeCategory::SignedInteger, bit_width_16),
      int32_("Int32", PrimitiveTypeCategory::SignedInteger, bit_width_32),
      int64_("Int64", PrimitiveTypeCategory::SignedInteger, bit_width_64),
      uint8_("UInt8", PrimitiveTypeCategory::UnsignedInteger, bit_width_8),
      uint16_("UInt16", PrimitiveTypeCategory::UnsignedInteger, bit_width_16),
      uint32_("UInt32", PrimitiveTypeCategory::UnsignedInteger, bit_width_32),
      uint64_("UInt64", PrimitiveTypeCategory::UnsignedInteger, bit_width_64),
      float32_("Float32", PrimitiveTypeCategory::FloatingPoint, bit_width_32),
      float64_("Float64", PrimitiveTypeCategory::FloatingPoint, bit_width_64),
      class_(NamedTypeSymbol::Kind::Interface, "ObjCClass"),
      id_(NamedTypeSymbol::Kind::Protocol, "ObjCId"),
      sel_(NamedTypeSymbol::Kind::Interface, "SEL" /* "ObjCSelector" */),

      // `pointer_` and `func_` do not have fixed names.  They can be "CPointer/CFunc"
      // or "ObjCPointer/ObjCFunc", depending on the parameter types.
      pointer_({}),
      func_({}),

      block_("ObjCBlock"),
      varray_("VArray")
{
    constexpr size_t PREALLOCATED_TYPE_COUNT = 8192;

    for (auto& map : types_) {
        map.reserve(PREALLOCATED_TYPE_COUNT);
    }
    type_order_.reserve(PREALLOCATED_TYPE_COUNT);
    register_type(unit_);
    register_type(bool_);
    register_type(int8_);
    register_type(int16_);
    register_type(int32_);
    register_type(int64_);
    register_type(uint8_);
    register_type(uint16_);
    register_type(uint32_);
    register_type(uint64_);
    register_type(float32_);
    register_type(float64_);
    register_type(class_);
    register_type(id_);
    register_type(sel_);

    // These types are ObjC built-ins.  They are not subjects for closure-depth
    // filtering, their reference levels must be initially zero.
    class_.set_zero_reference_level();
    id_.set_zero_reference_level();
    sel_.set_zero_reference_level();
}

PrimitiveTypeSymbol* Universe::get_signed_integer(size_t size) noexcept
{
    switch (size * char_width_) {
        case bit_width_8:
            return &int8_;
        case bit_width_16:
            return &int16_;
        case bit_width_32:
            return &int32_;
        case bit_width_64:
            return &int64_;
        default:
            return nullptr;
    }
}

PrimitiveTypeSymbol* Universe::get_unsigned_integer(size_t size) noexcept
{
    switch (size * char_width_) {
        case bit_width_8:
            return &uint8_;
        case bit_width_16:
            return &uint16_;
        case bit_width_32:
            return &uint32_;
        case bit_width_64:
            return &uint64_;
        default:
            return nullptr;
    }
}

PrimitiveTypeSymbol* Universe::get_float(size_t size) noexcept
{
    // We assume that the target platform supports IEC 60559 binary
    // floating-point arithmetic.  For non-conforming targets, the behavior of
    // mirrors using the float types is undefined.  In later C standards (C99+), the
    // conformity is guaranteed if the __STDC_IEC_559__ macro is predefined.
    switch (size * char_width_) {
        case bit_width_32:
            return &float32_;
        case bit_width_64:
            return &float64_;
        default:
            return nullptr;
    }
}

Type Universe::get_unexposed_type(size_t size, UnexposedTypeSymbol::Kind kind) noexcept
{
    if (!size) {
        assert(kind == UnexposedTypeSymbol::Kind::undefined);
        return Type(unit_);
    }

    switch (kind) {
        // _Complex is a special case.  Always convert it to VArray of two elements.  So
        // that
        //     long long _Complex sl;
        //     unsigned long long _Complex ul;
        //     signed char _Complex sc;
        //     unsigned char _Complex uc;
        //     float _Complex f;
        // is converted to
        //     var sl: VArray<Int64, $2> /*_Complex long long*/
        //     var ul: VArray<UInt64, $2> /*_Complex unsigned long long*/
        //     var sc: VArray<Int8, $2> /*_Complex signed char*/
        //     var uc: VArray<UInt8, $2> /*_Complex unsigned char*/
        //     var f: VArray<Float32, $2> /*_Complex float*/
        case UnexposedTypeSymbol::Kind::complex_float: {
            assert(size % 2 == 0);
            size /= 2;
            auto* symbol = get_float(size);
            return Type(symbol ? Type(*symbol) : get_unexposed_type(size, UnexposedTypeSymbol::Kind::undefined), 2);
        }
        case UnexposedTypeSymbol::Kind::complex_signed:
            assert(size % 2 == 0);
            return Type(get_unexposed_type(size / 2, UnexposedTypeSymbol::Kind::int_signed), 2);
        case UnexposedTypeSymbol::Kind::complex:
            assert(size % 2 == 0);
            return Type(get_unexposed_type(size / 2, UnexposedTypeSymbol::Kind::undefined), 2);

        default: {
            // If the type is actually a signed integer and can be represented by a single
            // Cangjie integer, prefer signed type.  So that
            //     _BitInt(8) s;
            //     unsigned _BitInt(8) u;
            // would be converted to
            //     var s: Int8 /*_BitInt(8)*/
            //     var u: UInt8 /*unsigned _BitInt(8)*/
            //
            // If the type cannot be represented by a single Cangjie integer (that is,
            // its width is different from 8, 16, 32, or 64) then it is converted to
            // VArray of Cangjie integers (always unsigned in this case).
            auto is_signed = kind == UnexposedTypeSymbol::Kind::int_signed;
            assert(is_signed || kind == UnexposedTypeSymbol::Kind::undefined);
            auto width = size * char_width_;
            if ((width % bit_width_64) == 0) {
                // The size is a multiple of 64bit words
                auto n = width / bit_width_64;
                return n == 1 ? Type(is_signed ? int64_ : uint64_) : Type(Type(uint64_), n);
            }
            if ((width % bit_width_32) == 0) {
                // The size is a multiple of 32bit words
                auto n = width / bit_width_32;
                return n == 1 ? Type(is_signed ? int32_ : uint32_) : Type(Type(uint32_), n);
            }
            if ((width % bit_width_16) == 0) {
                // The size is a multiple of 16bit words
                auto n = width / bit_width_16;
                return n == 1 ? Type(is_signed ? int16_ : uint16_) : Type(Type(uint16_), n);
            }
            // Give up in case of exotic CHAR_BIT not multiple to 8.  Anyway, Cangjie can
            // hardly ever support such platforms.
            assert((width % bit_width_8) == 0);

            auto n = width / bit_width_8;
            return n == 1 ? Type(is_signed ? int8_ : uint8_) : Type(Type(uint8_), n);
        }
    }
}

NonTypeSymbol& Universe::register_top_level_function(
    std::string name, Type return_type, std::vector<ParameterSymbol> parameters, Modifiers modifiers)
{
    return top_level_.add_function(std::move(name), std::move(return_type), std::move(parameters), modifiers);
}

[[nodiscard]] static TypeNamespace kind_to_typename(NamedTypeSymbol::Kind kind) noexcept
{
    switch (kind) {
        case NamedTypeSymbol::Kind::Protocol:
            return TypeNamespace::Protocols;
        case NamedTypeSymbol::Kind::Primitive:
            return TypeNamespace::Keywords;
        case NamedTypeSymbol::Kind::Struct:
        case NamedTypeSymbol::Kind::Enum:
        case NamedTypeSymbol::Kind::Union:
            return TypeNamespace::Tagged;
        default:
            return TypeNamespace::Primary;
    }
}

void Universe::register_type(NamedTypeSymbol& symbol)
{
    std::string_view name = symbol.name();
    auto type_namespace = kind_to_typename(symbol.kind());

    auto& types_map = this->types_map(type_namespace);
    assert(types_map.find(name) == types_map.end());

    types_map.try_emplace(name, &symbol);
    type_order_.emplace_back(TypeOrderElement{type_namespace, name});
}

NamedTypeSymbol* Universe::type(NamedTypeSymbol::Kind where, std::string_view name) const noexcept
{
    assert(where != NamedTypeSymbol::Kind::Primitive);
    return this->type(kind_to_typename(where), name);
}

NamedTypeSymbol* Universe::type(TypeNamespace where, std::string_view name) const
{
    auto& types_map = this->types_map(where);
    const auto it = types_map.find(name);
    return it == types_map.end() ? nullptr : it->second;
}

NamedTypeSymbol* Universe::type(std::string_view name) const
{
    for (std::uint8_t i = 0; i < TYPE_NAMESPACE_COUNT; ++i) {
        if (auto* result = type(static_cast<TypeNamespace>(i), name)) {
            return result;
        }
    }
    return nullptr;
}

void Universe::rename_type(NamedTypeSymbol& symbol, std::string new_name)
{
    assert(!new_name.empty());
    std::string_view old_name = symbol.name();
    assert(!old_name.empty());
    assert(new_name != old_name);
    const auto type_namespace = kind_to_typename(symbol.kind());
    auto& types_map = this->types_map(type_namespace);

    auto type_order_it = std::find(type_order_.begin(), type_order_.end(), TypeOrderElement{type_namespace, old_name});
    assert(type_order_it != type_order_.end());
    auto node = types_map.extract(old_name);
    assert(node);
    assert(node.key() == old_name);
    assert(node.mapped() == &symbol);
    symbol.rename(std::move(new_name));
    std::string_view new_name_view = symbol.name();
    node.key() = new_name_view;
    types_map.insert(std::move(node));
    type_order_it->name = new_name_view;
}

const NonTypeSymbol* Universe::global_non_type_symbol(std::string_view name) const noexcept
{
    return top_level_.find_function(name);
}

} // namespace objcgen
