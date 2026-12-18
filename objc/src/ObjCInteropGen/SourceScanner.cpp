// Copyright (c) Huawei Technologies Co., Ltd. 2025. All rights reserved.
// This source file is part of the Cangjie project, licensed under Apache-2.0
// with Runtime Library Exception.
//
// See https://cangjie-lang.cn/pages/LICENSE for license information.

#include "ClangSession.h"

#include <stack>

#include <clang-c/Index.h>
#include <clang/AST/ASTContext.h>
#include <clang/AST/Attr.h>
#include <clang/AST/DeclObjC.h>
#include <clang/Basic/Version.h>

#include "FatalException.h"
#include "Logging.h"
#include "Strings.h"
#include "Universe.h"

[[nodiscard]] static bool operator==(const CXType& lhs, const CXType& rhs) noexcept
{
    return !!clang_equalTypes(lhs, rhs);
}

[[nodiscard]] static bool operator==(const CXCursor& lhs, const CXCursor& rhs) noexcept
{
    return !!clang_equalCursors(lhs, rhs);
}

namespace objcgen {

class SourceScanner final : NonCopyable {
public:
    void visit(const CXCursor& cursor)
    {
        clang_visitChildren(cursor, visit, this);
    }

private:
    // See the comment in the 'get_owner_generic_type' method
    TypeDeclarationSymbol* last_interface_decl_ = nullptr;

    // Nesting stack.
    std::stack<NamedTypeSymbol*> current_;

    // We have to name the unnamed structs/unions/enums, use declaring file name +
    // incrementing index suffix
    std::unordered_map<std::string, NamedTypeSymbol*> unnamed_decls_;
    std::unordered_map<std::string, std::uint64_t> unnamed_decl_counts_;

    // Some symbols may be visited multiple times. Examples:
    // * The same symbol is processed multiple times because the corresponding
    //   header is shared between different translation units in one ClangSession.
    // * A method declaration can be repeated:
    //   - (void)foo;
    //   - (void)foo;
    // * A typedef can have multiple definitions:
    //   typedef int Int;
    //   typedef int32_t Int;
    // * A method or property declaration can be repeated in a category.
    // To avoid duplication, we will keep track visited symbols by their Unified
    // Symbol Resolution (USR).
    std::unordered_set<std::string> visited_symbols_;

    [[nodiscard]] NamedTypeSymbol* current_type() const noexcept
    {
        return current_.empty() ? nullptr : current_.top();
    }

    [[nodiscard]] TypeDeclarationSymbol& current_type_declaration() const noexcept
    {
        auto* named_type = current_type();
        assert(named_type);
        return named_type->as<TypeDeclarationSymbol>();
    }

    [[nodiscard]] std::size_t level() const noexcept
    {
        return current_.size();
    }

    [[nodiscard]] bool is_on_top_level() const noexcept
    {
        return current_.empty();
    }

    [[nodiscard]] TypeDeclarationSymbol& get_target_type_declaration();

    [[nodiscard]] std::vector<ParameterSymbol> get_function_parameters(const CXCursor& function_cursor);

    void add_top_level_function(const CXCursor& cursor);

    void add_property(std::string name, std::string getter, std::string setter, Modifiers modifiers);

    [[nodiscard]] Type get_method_result_type(const CXCursor& method_cursor);

    void add_member_method(const CXCursor& cursor, Modifiers modifiers);

    void add_constructor(const CXCursor& cursor);

    [[nodiscard]] std::string new_anonymous_name(const CXCursor& decl);

    [[nodiscard]] NamedTypeSymbol& get_unexposed_type_symbol(const CXType& type);

    [[nodiscard]] EnumDeclarationSymbol& create_enum_symbol(
        const CXCursor& decl, std::string name, const Location& loc);

    template <CXTypeKind kind> [[nodiscard]] NamedTypeSymbol& get_struct_union_enum_symbol(const CXType& type);

    [[nodiscard]] Type get_alias_type(const CXType& type, Nullability nullability);

    [[nodiscard]] NamedTypeSymbol& get_class_symbol(const CXType& type);

    [[nodiscard]] Type create_func_like_type(BuiltInTypeSymbol& func_like_symbol, const CXType& type);

    [[nodiscard]] Type type_like_symbol(const CXType& type, Nullability nullability = Nullability::Unspecified);

    void visit(const CXCursor& cursor, NamedTypeSymbol& symbol);

    [[nodiscard]] static CXChildVisitResult visit(CXCursor cursor, CXCursor parent, void* data)
    {
        static_cast<SourceScanner*>(data)->visit_impl(cursor, parent);
        return CXChildVisit_Continue;
    }

    // See the comment to 'visited_symbols_'.  This method return true if the symbol
    // under 'cursor' is considered to be fully processed and should not be visited
    // anymore.
    [[nodiscard]] bool is_fully_processed(const CXCursor& cursor);

    void visit_impl(const CXCursor& cursor, const CXCursor& parent);

    /**
     * Get the generic type declaration the currently processed type parameter
     * belongs to.
     */
    [[nodiscard]] TypeDeclarationSymbol& get_owner_generic_type() const noexcept;

    [[nodiscard]] Type get_type_parameter(const CXType& type, Nullability nullability) const;
};

class ClangSessionImpl final : public ClangSession, private NonCopyable {
    const CXIndex index_;
    SourceScanner scanner_;

public:
    ClangSessionImpl() noexcept : index_(clang_createIndex(0, 1))
    {
    }

    ~ClangSessionImpl() override;

    [[nodiscard]] CXIndex index() const
    {
        return index_;
    }

    [[nodiscard]] SourceScanner& scanner()
    {
        return scanner_;
    }

private:
    void parse_sources(const std::vector<std::string>& files, const std::vector<std::string>& arguments) override;
};

std::unique_ptr<ClangSession> ClangSession::create()
{
    return std::make_unique<ClangSessionImpl>();
}

ClangSessionImpl::~ClangSessionImpl()
{
    clang_disposeIndex(index());
}

class String : NonCopyable {
public:
    explicit String(CXString string) noexcept : string_(string)
    {
    }

    ~String()
    {
        clang_disposeString(string_);
    }

    [[nodiscard]] bool empty() const noexcept
    {
        const auto* data = c_str();
        return !data || !*data;
    }

    [[nodiscard]] const char* c_str() const noexcept
    {
        return clang_getCString(string_);
    }

    [[nodiscard]] std::string string() const
    {
        return clang_getCString(string_);
    }

    [[nodiscard]] std::string_view string_view() const noexcept
    {
        return clang_getCString(string_);
    }

private:
    CXString string_;
};

static std::ostream& operator<<(std::ostream& stream, const String& string)
{
    return stream << string.string_view();
}

[[nodiscard]] static std::string as_string(CXString string)
{
    return String(string).string();
}

[[nodiscard]] static bool is_valid(const CXCursor& cursor) noexcept
{
    return !clang_isInvalid(cursor.kind);
}

[[nodiscard]] static bool is_valid(const CXType& type) noexcept
{
    return type.kind != CXType_Invalid;
}

[[nodiscard]] static bool is_canonical(const CXCursor& cursor) noexcept
{
    assert(is_valid(cursor));
    const auto canonical = clang_getCanonicalCursor(cursor);
    assert(is_valid(canonical));
    return cursor == canonical;
}

[[nodiscard]] static bool is_defining(const CXCursor& cursor) noexcept
{
    assert(is_valid(cursor));
    const auto definition = clang_getCursorDefinition(cursor);
    if (!is_valid(definition))
        return true;
    return cursor == definition;
}

[[nodiscard]] static bool is_defining(const CXType& type, const CXCursor& cursor) noexcept
{
    assert(is_valid(type));
    assert(is_valid(cursor));
    const auto declaration = clang_getTypeDeclaration(type);
    assert(is_valid(declaration));
    return cursor == declaration;
}

[[nodiscard]] static bool is_null_location(const CXSourceLocation& loc) noexcept
{
    return clang_equalLocations(loc, clang_getNullLocation());
}

[[nodiscard]] static Location get_location(const CXCursor& decl)
{
    assert(is_valid(decl));
    auto loc = clang_getCursorLocation(decl);
    if (is_null_location(loc)) {
        return {};
    }
    Location location;
    CXFile file;
    clang_getFileLocation(loc, &file, &location.pos_.line_, &location.pos_.col_, nullptr);
    if (!file) {
        return {};
    }
    location.file_ = std::filesystem::u8path(String(clang_getFileName(file)).c_str());
    if (!location.file_.is_absolute()) {
        location.file_ = std::filesystem::absolute(location.file_);
    }
    return location;
}

[[nodiscard]] static std::string declaring_file_name(const CXCursor& decl)
{
    assert(is_valid(decl));
    auto location = get_location(decl);
    assert(location.file_.has_stem());
    return location.file_.stem().u8string();
}

template <class Decl>
[[nodiscard]] static const std::enable_if_t<std::is_base_of_v<clang::Decl, Decl>, Decl>& cursor_to_decl(
    const CXCursor& cursor)
{
    const auto* decl = llvm::dyn_cast_or_null<Decl>(&cursor_to_decl<clang::Decl>(cursor));
    assert(decl);
    return *decl;
}

template <> [[nodiscard]] const clang::Decl& cursor_to_decl<clang::Decl>(const CXCursor& cursor)
{
    const auto* decl = static_cast<const clang::Decl*>(cursor.data[0]);
    assert(decl);
    return *decl;
}

[[nodiscard]] static clang::QualType type_to_qual_type(const CXType& type)
{
    return clang::QualType::getFromOpaquePtr(type.data[0]);
}

[[nodiscard]] bool is_actually_function_type(const CXType& type) noexcept
{
    switch (clang_getCanonicalType(type).kind) {
        case CXType_FunctionNoProto:
        case CXType_FunctionProto:
            return true;
        default:
            return false;
    }
}

Type SourceScanner::create_func_like_type(BuiltInTypeSymbol& func_like_symbol, const CXType& type)
{
    assert(type.kind == CXType_FunctionProto || type.kind == CXType_FunctionNoProto || type.kind == CXType_Typedef);
    assert(is_actually_function_type(type));

    // clang_getNumArgTypes, clang_getResultType, and clang_getArgType work for type
    // aliases of function types as well
    int num_arg_types = clang_getNumArgTypes(type);
    assert(num_arg_types >= 0);
    std::vector<Type> parameters;
    parameters.reserve(static_cast<size_t>(num_arg_types) + 1);
    parameters.emplace_back(type_like_symbol(clang_getResultType(type)));
    for (int i = 0; i < num_arg_types; ++i) {
        parameters.emplace_back(type_like_symbol(clang_getArgType(type, static_cast<unsigned>(i))));
    }
    return {func_like_symbol, std::move(parameters)};
}

template <class... Q> [[nodiscard]] static std::string_view remove_qualifiers(std::string_view str, Q&&... qualifiers)
{
    bool removed;
    do {
        removed = false;
        (..., [&str, &removed](auto&& qualifier) {
            if (starts_with(str, qualifier)) {
                str = str.substr(qualifier.size());
                removed = true;
            }
        }(std::forward<Q>(qualifiers)));
    } while (removed);
    return str;
}

[[nodiscard]] static std::string_view get_unqualified_type_name(std::string_view name)
{
    return remove_qualifiers(name, "const "sv, "volatile "sv, "restrict "sv);
}

[[nodiscard]] static std::string_view get_unqualified_type_name(const String& name)
{
    assert(!name.empty());
    return get_unqualified_type_name(name.string_view());
}

std::string SourceScanner::new_anonymous_name(const CXCursor& decl)
{
    // This is an unnamed (not anonymous) struct/union/enum.  Like this:
    //
    // struct {} x;
    // union {} y;
    // enum { a };
    // enum { b } x;
    //
    // NOTE. For unnamed struct/union/enum used to declare a typedef:
    //
    // typedef struct {} A;
    // typedef union {} B;
    // typedef enum { a } A;
    //
    // 'clang_Cursor_isAnonymous' returns false.  They are processed in
    // 'get_struct_union_enum_name'.
    assert(clang_Cursor_isAnonymous(decl));
    auto file_name_original = declaring_file_name(decl);
    std::string file_name;
    file_name.reserve(file_name_original.size());
    for (unsigned char c : file_name_original) {
        if (isalnum(c) || c == '_') {
            file_name += c;
        } else {
            file_name += '_';
        }
    }

    std::uint64_t index = 1;
    if (auto&& [item, inserted] = unnamed_decl_counts_.try_emplace(file_name, index); !inserted) {
        index = ++item->second;
    }
    return "__" + file_name + '_' + std::to_string(index);
}

[[nodiscard]] static std::string get_struct_union_enum_name(const CXCursor& decl, const CXType& type)
{
    assert(!clang_Cursor_isAnonymous(decl));
    String name(clang_getCursorSpelling(decl));
    if constexpr (CLANG_VERSION_MAJOR >= 16) {
        assert(!name.empty());
        return name.string();
    } else {
        if (!name.empty()) {
            return name.string();
        }
        // This is an unnamed (not anonymous) struct/union/enum used to declare a
        // typedef.  Like this:
        //
        // typedef struct {} A;
        // typedef union {} B;
        // typedef enum { a } A;
        //
        // In clang versions >=16, no additional processing is needed, because
        // 'clang_getCursorSpelling' returns the name of the typedef.
        //
        // In older versions, 'clang_getCursorSpelling' returns an empty string.  In
        // this case we use 'clang_getTypeSpelling' for obtaining the name.
        String type_name(clang_getTypeSpelling(type));
        return std::string(get_unqualified_type_name(type_name));
    }
}

[[nodiscard]] static Nullability get_nullability(const CXType& type)
{
    switch (clang_Type_getNullability(type)) {
        case CXTypeNullability_NonNull:
            return Nullability::Nonnull;
        case CXTypeNullability_Nullable:
#if CLANG_VERSION_MAJOR >= 12
        case CXTypeNullability_NullableResult:
#endif
            return Nullability::Nullable;
        default:
            return Nullability::Unspecified;
    }
}

constexpr std::string_view str_id = "id";
constexpr std::string_view str_class = "Class";
constexpr std::string_view str_sel = "SEL";

[[nodiscard]] static NamedTypeSymbol* get_typedef_symbol(const CXCursor& cursor, std::string_view name) noexcept
{
    assert(cursor.kind == CXCursor_TypedefDecl);
    auto& universe = Universe::get();
    if constexpr (CLANG_VERSION_MAJOR >= 22) {
        auto cx_target = clang_getTypedefDeclUnderlyingType(cursor);
        assert(is_valid(cx_target));
        switch (cx_target.kind) {
            case CXType_ObjCId:
                if (name == str_id) {
                    return &universe.id();
                }
                break;
            case CXType_ObjCClass:
                if (name == str_class) {
                    return &universe.clazz();
                }
                break;
            case CXType_ObjCSel:
                if (name == str_sel) {
                    return &universe.sel();
                }
                break;
            default:
                break;
        }
    }
    return universe.type(NamedTypeSymbol::Kind::TypeDef, name);
}
[[nodiscard]] static UnexposedTypeSymbol::Kind get_unexposed_type_kind(const CXType& type)
{
    const auto& cpp_type = *type_to_qual_type(type);
    const auto* complex_type = cpp_type.getAs<clang::ComplexType>();
    if (complex_type) {
        const auto& et = *complex_type->getElementType();
        return et.isRealFloatingType()              ? UnexposedTypeSymbol::Kind::complex_float
            : et.isSignedIntegerOrEnumerationType() ? UnexposedTypeSymbol::Kind::complex_signed
                                                    : UnexposedTypeSymbol::Kind::complex;
    }
    return cpp_type.isSignedIntegerOrEnumerationType() ? UnexposedTypeSymbol::Kind::int_signed
                                                       : UnexposedTypeSymbol::Kind::undefined;
}

[[nodiscard]] static UnexposedTypeSymbol& create_unexposed_type_symbol(const CXType& type, std::string name)
{
    auto size = clang_Type_getSizeOf(type);
    return Universe::get().register_type<UnexposedTypeSymbol>(
        std::move(name), size < 0 ? 0 : static_cast<size_t>(size), get_unexposed_type_kind(type));
}

NamedTypeSymbol& SourceScanner::get_unexposed_type_symbol(const CXType& type)
{
    assert(!is_valid(clang_getTypeDeclaration(type)));
    String name(clang_getTypeSpelling(type));
    auto unqualified_name = get_unqualified_type_name(name);
    auto* symbol = Universe::get().type(NamedTypeSymbol::Kind::Unexposed, unqualified_name);
    return symbol ? *symbol : create_unexposed_type_symbol(type, std::string(unqualified_name));
}

[[nodiscard]] static TypeDeclarationSymbol& create_struct_union_symbol(
    NamedTypeSymbol::Kind symbol_kind, std::string name, const Location& loc)
{
    assert(symbol_kind == NamedTypeSymbol::Kind::Struct || symbol_kind == NamedTypeSymbol::Kind::Union);
    return Universe::get().register_type<TypeDeclarationSymbol>(symbol_kind, std::move(name), loc);
}

EnumDeclarationSymbol& SourceScanner::create_enum_symbol(const CXCursor& decl, std::string name, const Location& loc)
{
    assert(decl.kind == CXCursor_EnumDecl);
    auto underlying_type = clang_getEnumDeclIntegerType(decl);
    assert(is_valid(underlying_type));
    return Universe::get().register_type<EnumDeclarationSymbol>(
        std::move(name), loc, type_like_symbol(underlying_type).symbol().as<NamedTypeSymbol>());
}

template <CXTypeKind type_kind> NamedTypeSymbol& SourceScanner::get_struct_union_enum_symbol(const CXType& type)
{
    static_assert(type_kind == CXType_Record || type_kind == CXType_Enum);
    auto decl = clang_getTypeDeclaration(type);
    assert(decl.kind == CXCursor_StructDecl || decl.kind == CXCursor_UnionDecl || decl.kind == CXCursor_EnumDecl);
    assert(!clang_Cursor_isAnonymousRecordDecl(decl) &&
        "Anonymous struct must have been processed already in 'visit_impl'");
    NamedTypeSymbol::Kind symbol_kind;
    if constexpr (type_kind == CXType_Record) {
        symbol_kind = decl.kind == CXCursor_StructDecl ? NamedTypeSymbol::Kind::Struct : NamedTypeSymbol::Kind::Union;
    } else {
        symbol_kind = NamedTypeSymbol::Kind::Enum;
    }
    if (clang_Cursor_isAnonymous(decl)) {
        auto decl_usr = as_string(clang_getCursorUSR(decl));
        auto it = unnamed_decls_.find(decl_usr);
        if (it != unnamed_decls_.end()) {
            return *it->second;
        }
        auto name = new_anonymous_name(decl);
        assert(!name.empty());
        auto* symbol = Universe::get().type(symbol_kind, name);
        if (symbol) {
            return *symbol;
        }
        auto loc = get_location(decl);
        assert(!loc.is_null());
        if constexpr (type_kind == CXType_Record) {
            symbol = &create_struct_union_symbol(symbol_kind, std::move(name), loc);
        } else {
            symbol = &create_enum_symbol(decl, std::move(name), loc);
        }
        assert(unnamed_decls_.find(decl_usr) == unnamed_decls_.end());
        unnamed_decls_.try_emplace(std::move(decl_usr), symbol);
        return *symbol;
    }
    auto name = get_struct_union_enum_name(decl, type);
    assert(!name.empty());
    auto* symbol = Universe::get().type(symbol_kind, name);
    if (symbol) {
        return *symbol;
    }
    auto loc = get_location(decl);
    if (loc.is_null()) {
        // A built-in declaration that has no file location.  Represent it as unexposed.
        return create_unexposed_type_symbol(type, std::move(name));
    }
    if constexpr (type_kind == CXType_Record) {
        return create_struct_union_symbol(symbol_kind, std::move(name), loc);
    } else {
        return create_enum_symbol(decl, std::move(name), loc);
    }
}

Type SourceScanner::get_alias_type(const CXType& type, Nullability nullability)
{
    assert(type.kind == CXType_Typedef);
    auto decl = clang_getTypeDeclaration(type);
    assert(is_valid(decl));
    String cx_name(clang_getCursorSpelling(decl));
    auto sv_name = cx_name.string_view();
    assert(!sv_name.empty());
    auto* symbol = get_typedef_symbol(decl, sv_name);
    if (!symbol) {
        auto cx_target = clang_getTypedefDeclUnderlyingType(decl);
        assert(is_valid(cx_target));
        auto target = type_like_symbol(cx_target);
        const auto& target_symbol = target.symbol();
        if (target.is_optionable_reference()) {
            if (target.nullability() == Nullability::Unspecified) {
                target.set_nullability(Nullability::Nonnull);
            }
        } else if (const auto* target_as_alias = dynamic_cast<const TypeAliasSymbol*>(&target_symbol);
            target_as_alias && target.nullability() == Nullability::Nullable &&
            target_as_alias->target().nullability() == Nullability::Nullable) {
            target.set_nullability(Nullability::Nonnull);
        }
        const auto* target_as_named = dynamic_cast<const NamedTypeSymbol*>(&target_symbol);
        if (target_as_named && target_as_named->name() == sv_name) {
            // This can be one of the following:
            //
            // typedef id<MyProtocol> MyProtocol;
            // typedef struct MyStruct { ... } MyStruct;
            // typedef int Int32;
            //
            // Do not create such typedef at all.  Use directly its target everywhere.  But
            // set nullability if it is explicitly specified.
            if (nullability != Nullability::Unspecified) {
                target.set_nullability(nullability);
            }
            return target;
        }
        symbol =
            &Universe::get().register_type<TypeAliasSymbol>(cx_name.string(), get_location(decl), std::move(target));
    }
    return Type(*symbol, nullability);
}

NamedTypeSymbol& SourceScanner::get_class_symbol(const CXType& type)
{
    assert(type.kind == CXType_ObjCInterface);
    auto decl = clang_getTypeDeclaration(type);
    assert(is_valid(decl));
    assert(decl.kind == CXCursor_ObjCInterfaceDecl);
    String cx_name(clang_getCursorSpelling(decl));
    assert(!cx_name.empty());
    auto& universe = Universe::get();
    auto* symbol = universe.type(NamedTypeSymbol::Kind::Interface, cx_name.string_view());
    if (symbol) {
        return *symbol;
    }
    auto s_name = cx_name.string();
    auto loc = get_location(decl);
    if (!loc.is_null()) {
        return universe.register_type<TypeDeclarationSymbol>(NamedTypeSymbol::Kind::Interface, std::move(s_name), loc);
    }
    // The only CXType_ObjCInterface type without a declaration in a source file
    // must be the built-in class Protocol.  Currently it is not supported by
    // interop and has no declaration at the Cangjie side either.  However, we
    // create the corresponding symbol.  References to it will be commented out in
    // the normal mode (but not in experimental).  Also, it is not a subject for
    // closure-depth filtering, so its reference level is initially zero.
    if (s_name == "Protocol") {
        return universe.register_type<TypeDeclarationSymbol>(NamedTypeSymbol::Kind::Interface, std::move(s_name), loc);
    }
    // A built-in declaration that has no file location.  Represent it as unexposed.
    return create_unexposed_type_symbol(type, std::move(s_name));
}

static TypeDeclarationSymbol& get_type_declaration(const CXCursor& cursor, NamedTypeSymbol::Kind kind)
{
    auto& universe = Universe::get();
    String name(clang_getCursorSpelling(cursor));
    auto* result = universe.type(kind, name.string_view());
    return result ? result->as<TypeDeclarationSymbol>()
                  : universe.register_type<TypeDeclarationSymbol>(kind, name.string(), get_location(cursor));
}

[[nodiscard]] static TypeDeclarationSymbol& protocol_symbol(const CXType& objc_object_type, unsigned i)
{
    assert(objc_object_type.kind == CXType_ObjCObject);
    assert(i < clang_Type_getNumObjCProtocolRefs(objc_object_type));
    auto protocol_decl = clang_Type_getObjCProtocolDecl(objc_object_type, i);
    assert(protocol_decl.kind == CXCursor_ObjCProtocolDecl);
    return get_type_declaration(protocol_decl, NamedTypeSymbol::Kind::Protocol);
}

struct UndecorateResult {
    std::string_view undecorated_type_name;
    std::vector<Type> protocols;
};

[[nodiscard]] static TypeDeclarationSymbol& get_protocol_by_name(std::string_view name)
{
    auto& universe = Universe::get();
    auto* protocol = universe.type(NamedTypeSymbol::Kind::Protocol, std::string(name));
    return protocol ? protocol->as<TypeDeclarationSymbol>() : universe.id();
}

[[nodiscard]] static std::string_view remove_arc_ownership_qualifier(std::string_view str)
{
    return remove_qualifiers(str, "__strong "sv, "__weak "sv, "__unsafe_unretained "sv, "__autoreleasing "sv);
}

/**
 * The type parameter name can be specified with a narrowing protocol.  Like in
 * this sample (`T<NSCopying>` instead of just `T`):
 * <pre>
 *     @interface A<T> : NSObject
 *     - (void) foo: (T <NSCopying>) x;
 *     @end
 * </pre>
 *
 * Also the type parameter name can be prefixed with the ARC ownership qualifier and/or `const`.
 *
 * <p> We need a pure name without any "decorations", to make it possible to
 * find the parameter in its owner's parameter list.  The pure name hardly can
 * be obtained with the libclang API.  Let us "undecorate" it by ourselves.
 */
[[nodiscard]] static UndecorateResult undecorate_parameter_type_name(std::string_view decorated_type_name)
{
    auto without_prefix = remove_arc_ownership_qualifier(get_unqualified_type_name(decorated_type_name));
    auto opening_bracket = without_prefix.find('<');
    if (opening_bracket == std::string_view::npos || without_prefix.back() != '>') {
        return {without_prefix, {}};
    }
    auto protocol_names = without_prefix.substr(opening_bracket + 1, without_prefix.size() - opening_bracket - 2);
    std::vector<Type> protocols;
    for (;;) {
        auto comma = protocol_names.find(',');
        if (comma == std::string_view::npos) {
            protocols.emplace_back(get_protocol_by_name(protocol_names));
            break;
        }
        protocols.emplace_back(get_protocol_by_name(protocol_names.substr(0, comma)));
        protocol_names = protocol_names.substr(comma + 1);
    }
    return {without_prefix.substr(0, opening_bracket), protocols};
}

[[nodiscard]] static PrimitiveTypeSymbol* get_primitive_type_symbol(const CXType& type)
{
    auto size = clang_Type_getSizeOf(type);
    switch (type.kind) {
        case CXType_Void:
            assert(size == CXTypeLayoutError_Incomplete);
            return &Universe::get().unit();
        case CXType_Bool:
            assert(size > 0);
            return &Universe::get().boolean();
        case CXType_Char_U: // 'char' on platforms where 'char' is unsigned
        case CXType_UChar:  // explicit 'unsigned char'
        case CXType_UShort:
        case CXType_UInt:
        case CXType_ULong:
        case CXType_ULongLong:
            return Universe::get().get_unsigned_integer(static_cast<size_t>(size));
        case CXType_Char_S: // 'char' on platforms where 'char' is signed
        case CXType_SChar:  // explicit 'signed char'
        case CXType_Short:
        case CXType_Int:
        case CXType_Long:
        case CXType_LongLong:
            return Universe::get().get_signed_integer(static_cast<size_t>(size));
        case CXType_Float:
        case CXType_Double:
        case CXType_LongDouble:
            return Universe::get().get_float(static_cast<size_t>(size));
        default:
            assert(size > 0);
            return nullptr;
    }
}

class CategoryDeclarationSymbol final : public TypeDeclarationSymbol {
public:
    explicit CategoryDeclarationSymbol(std::string name, TypeDeclarationSymbol& interface)
        : TypeDeclarationSymbol(Kind::Category, std::move(name), {}), interface_(&interface)
    {
    }

    [[nodiscard]] TypeDeclarationSymbol& interface() const noexcept
    {
        return *interface_;
    }

private:
    TypeDeclarationSymbol* const interface_;
};

TypeDeclarationSymbol& SourceScanner::get_owner_generic_type() const noexcept
{
    // Type declarations nested in ObjC interfaces are visited NOT as children of
    // those interfaces, but as top-level types (not having parents formally).  But
    // they can reference type parameters of their actual parents!
    //
    // For example:
    //     @interface M <__covariant ElementT>
    //     typedef ElementT E;
    //     @end
    //
    // In this example the declaration of the type ElementT will be visited as a
    // child of the top-level E declaration, but we need the information about its
    // real generic Objective-C owner which is M in this case.  Luckily, such nested
    // non-ObjC declarations are visited right after processing their real owners.
    // So that we can track the previous ObjC declaration and use it for type
    // parameter lookup here.
    //
    // It seems macOS/iOS system headers do not declare nested types, but they are
    // usual in GNUstep.  For example the GSSetEnumeratorBlock typedef, which is
    // defined in the middle of the NSSet<ElementT> definition and references the
    // ElementT type parameter.
    if (!is_on_top_level()) {
        auto& owner_type = current_type_declaration();
        switch (owner_type.kind()) {
            case NamedTypeSymbol::Kind::Interface:
            case NamedTypeSymbol::Kind::Category:
                return owner_type;
            default:
                break;
        }
    }
    assert(last_interface_decl_);
    assert(last_interface_decl_->is(NamedTypeSymbol::Kind::Interface) ||
        last_interface_decl_->is(NamedTypeSymbol::Kind::Category));
    return *last_interface_decl_;
}

Type SourceScanner::get_type_parameter(const CXType& type, Nullability nullability) const
{
    String decorated_type_name(clang_getTypeSpelling(type));
    auto [undecorated_type_name, protocols] = undecorate_parameter_type_name(decorated_type_name.string_view());
    auto& owner_type = get_owner_generic_type();
    const auto parameter_count = owner_type.parameter_count();
    for (std::size_t i = 0; i < parameter_count; ++i) {
        auto* parameter = &owner_type.parameter(i);
        if (parameter->name() == undecorated_type_name) {
            if (owner_type.kind() == NamedTypeSymbol::Kind::Category) {
                auto& interface = owner_type.as<CategoryDeclarationSymbol>().interface();
                assert(parameter_count == interface.parameter_count());
                parameter = &interface.parameter(i);
            }
            return Type(*parameter, std::move(protocols), nullability);
        }
    }
    assert(false && "Unknown type parameter");
    return {};
}

struct ModifiedType {
    CXType modified_cxtype;
    Nullability nullability;
};

// If 'cxtype' is attributed, "unpack" the modified type and return a structure with the following two fields:
//   - modified_cxtype - the original type the attributes are applied to.
//   - nullability - the nullability of 'cxtype'.  That is attributed type is needed for.  Attributes other than
//     nullability are ignored so far.
// If 'cxtype' is not attributed, return std::nullopt.
[[nodiscard]] static std::optional<ModifiedType> get_possibly_modified_type(const CXType& cxtype)
{
    switch (cxtype.kind) {
        case CXType_Unexposed: {
            // Libclang bug?  Sometimes the kind of actually CXType_Attributed types is unexpectedly reported as
            // CXType_Unexposed. Try to call clang_Type_getModifiedType.  If it returns a valid value, assume the type
            // is indeed CXType_Attributed.
            ModifiedType modified_cxtype;
            modified_cxtype.modified_cxtype = clang_Type_getModifiedType(cxtype);
            if (modified_cxtype.modified_cxtype.kind == CXType_Invalid) {
                return std::nullopt;
            }
            modified_cxtype.nullability = get_nullability(cxtype);
            return modified_cxtype;
        }
        case CXType_Attributed: {
            ModifiedType modified_cxtype;
            modified_cxtype.modified_cxtype = clang_Type_getModifiedType(cxtype);
            assert(modified_cxtype.modified_cxtype.kind != CXType_Invalid);
            modified_cxtype.nullability = get_nullability(cxtype);
            return modified_cxtype;
        }
        default:
            return std::nullopt;
    }
}

Type SourceScanner::type_like_symbol(const CXType& type, Nullability nullability)
{
    assert(type.kind != CXType_Invalid);

    auto modified_cxtype = get_possibly_modified_type(type);
    if (modified_cxtype) {
        return type_like_symbol(modified_cxtype->modified_cxtype, modified_cxtype->nullability);
    }

    switch (type.kind) {
        case CXType_ObjCObject: {
            auto baseCXType = clang_Type_getObjCObjectBaseType(type);
            if (baseCXType.kind == CXType_ObjCId) {
                // This is `id` qualified with a list of protocols (`id<Protocol1, Protocol2>`)
                auto& id_type = Universe::get().id();
                auto num_protocols = clang_Type_getNumObjCProtocolRefs(type);
                assert(num_protocols);
                if (num_protocols == 1) {
                    // In Cangjie, `id` qualified with just one protocol can be represented as a
                    // reference-to-interface.
                    return Type(protocol_symbol(type, 0), nullability);
                }
                std::vector<Type> protocols;
                protocols.reserve(num_protocols);
                for (decltype(num_protocols) i = 0; i < num_protocols; ++i) {
                    protocols.emplace_back(protocol_symbol(type, i), Nullability::Nonnull);
                }
                return Type(id_type, std::move(protocols), nullability);
            }

            // This is a generic class qualified with a list of type arguments
            // (`NSArray<SomeClass>`)
            auto base_type = type_like_symbol(baseCXType, nullability);
            auto type_arg_count = clang_Type_getNumObjCTypeArgs(type);
            std::vector<Type> type_args;
            type_args.reserve(type_arg_count);
            for (decltype(type_arg_count) i = 0; i < type_arg_count; ++i) {
                auto& type_arg = type_args.emplace_back(type_like_symbol(clang_Type_getObjCTypeArg(type, i)));
                switch (type_arg.kind()) {
                    case Type::Kind::Named:
                    case Type::Kind::TypeParam:
                        // Type arguments cannot have explicitly specified nullability.
                        type_arg.set_nullability(Nullability::Nonnull);
                        break;
                    default:
                        break;
                }
            }
            base_type.set_parameters(std::move(type_args));
            return base_type;
        }

        case CXType_ObjCObjectPointer:
            return type_like_symbol(clang_getPointeeType(type), nullability);

        case CXType_Pointer: {
            auto pointee_cxtype = clang_getPointeeType(type);
            auto pointee = type_like_symbol(pointee_cxtype);
            if (is_actually_function_type(pointee_cxtype)) {
                assert(pointee.canonical_type().kind() == Type::Kind::Function);
                return pointee;
            }
            return {Universe::get().pointer(), {std::move(pointee)}};
        }

        case CXType_BlockPointer: {
            auto pointee_cxtype = clang_getPointeeType(type);
            modified_cxtype = get_possibly_modified_type(pointee_cxtype);
            return create_func_like_type(
                Universe::get().block(), modified_cxtype ? modified_cxtype->modified_cxtype : pointee_cxtype);
        }

        case CXType_Elaborated:
            return type_like_symbol(clang_Type_getNamedType(type), nullability);

        case CXType_Unexposed:
            return Type(get_unexposed_type_symbol(type), nullability);

        case CXType_ObjCTypeParam:
            return get_type_parameter(type, nullability);

        case CXType_FunctionProto:
        case CXType_FunctionNoProto:
            return create_func_like_type(Universe::get().func(), type);

        case CXType_IncompleteArray:
            return Type(type_like_symbol(clang_getArrayElementType(type)), 0);

        case CXType_ConstantArray:
            return Type(
                type_like_symbol(clang_getArrayElementType(type)), static_cast<size_t>(clang_getArraySize(type)));

#if CLANG_VERSION_MAJOR >= 11
        case CXType_Atomic: {
            auto value_type = clang_Type_getValueType(type);
            assert(is_valid(value_type));
            return type_like_symbol(value_type);
        }
#endif

        case CXType_ObjCId:
            return Type(Universe::get().id(), nullability);

        case CXType_ObjCClass:
            return Type(Universe::get().clazz(), nullability);

        case CXType_ObjCSel:
            return Type(Universe::get().sel(), nullability);

        case CXType_ObjCInterface:
            assert(clang_getCanonicalType(type) == type);
            return Type(get_class_symbol(type), nullability);

        case CXType_Typedef:
            // It makes sense to call clang_getCanonicalType(type) if needed
            return get_alias_type(type, nullability);

        case CXType_Record:
            return Type(get_struct_union_enum_symbol<CXType_Record>(type), nullability);

        case CXType_Enum:
            return Type(get_struct_union_enum_symbol<CXType_Enum>(type), nullability);

        default: {
            // CXType_Attributed should have been processed in the beginning of
            // the function (inside the 'get_possibly_modified_type' call).
            assert(type.kind != CXType_Attributed);

            auto* primitive_type_symbol = get_primitive_type_symbol(type);
            return primitive_type_symbol ? Type(*primitive_type_symbol)
                                         : Type(get_unexposed_type_symbol(type), nullability);
        }
    }
}

TypeDeclarationSymbol& SourceScanner::get_target_type_declaration()
{
    auto& decl = current_type_declaration();
    return decl.is(NamedTypeSymbol::Kind::Category) ? decl.as<CategoryDeclarationSymbol>().interface() : decl;
}

void SourceScanner::add_property(std::string name, std::string getter, std::string setter, Modifiers modifiers)
{
    assert(!is_on_top_level());
    get_target_type_declaration().add_property(std::move(name), std::move(getter), std::move(setter), modifiers);
}

[[nodiscard]] static bool is_init_method(const CXCursor& cursor) noexcept
{
    assert(cursor.kind == CXCursor_ObjCInstanceMethodDecl);
    return cursor_to_decl<clang::ObjCMethodDecl>(cursor).getMethodFamily() == clang::ObjCMethodFamily::OMF_init;
}

std::vector<ParameterSymbol> SourceScanner::get_function_parameters(const CXCursor& function_cursor)
{
    auto num_args = clang_Cursor_getNumArguments(function_cursor);
    assert(num_args >= 0);
    auto n = static_cast<unsigned>(num_args);
    std::vector<ParameterSymbol> parameters;
    parameters.reserve(n);
    for (unsigned i = 0; i < n; ++i) {
        auto param_cursor = clang_Cursor_getArgument(function_cursor, i);
        parameters.emplace_back(
            as_string(clang_getCursorSpelling(param_cursor)), type_like_symbol(clang_getCursorType(param_cursor)));
    }
    return parameters;
}

[[nodiscard]] static bool has_overloadable_attribute(const CXCursor& cursor)
{
    const auto& decl = cursor_to_decl<clang::FunctionDecl>(cursor);
    if (!decl.hasAttrs()) {
        return false;
    }
    const auto& attrs = decl.getAttrs();
    return std::any_of(
        attrs.begin(), attrs.end(), [](const auto* attr) { return attr->getKind() == clang::attr::Overloadable; });
}

void SourceScanner::add_top_level_function(const CXCursor& cursor)
{
    assert(is_on_top_level());
    String name(clang_getCursorSpelling(cursor));
    auto return_type = type_like_symbol(clang_getCursorResultType(cursor));
    auto params = get_function_parameters(cursor);
    Modifiers modifiers = has_overloadable_attribute(cursor) ? ModifierOverloadable : 0;
    Universe::get().register_top_level_function(
        name.string(), get_location(cursor), std::move(return_type), std::move(params), modifiers);
}

Type SourceScanner::get_method_result_type(const CXCursor& method_cursor)
{
    auto cx_result_type = clang_getCursorResultType(method_cursor);
    auto modified_cx_result_type = get_possibly_modified_type(cx_result_type);
    return modified_cx_result_type
        ? type_like_symbol(modified_cx_result_type->modified_cxtype, modified_cx_result_type->nullability)
        : type_like_symbol(cx_result_type);
}

void SourceScanner::add_member_method(const CXCursor& cursor, Modifiers modifiers)
{
    assert(!is_on_top_level());
    get_target_type_declaration().add_member_method(as_string(clang_getCursorSpelling(cursor)),
        get_method_result_type(cursor), get_function_parameters(cursor), modifiers);
}

void SourceScanner::add_constructor(const CXCursor& cursor)
{
    assert(!is_on_top_level());
    get_target_type_declaration().add_constructor(
        as_string(clang_getCursorSpelling(cursor)), get_method_result_type(cursor), get_function_parameters(cursor));
}

[[nodiscard]] static std::array<uint64_t, 2> get_enum_constant_value(const CXCursor& cursor)
{
    static_assert(llvm::APInt::APINT_WORD_SIZE == sizeof(uint64_t));
    auto val = cursor_to_decl<clang::EnumConstantDecl>(cursor).getInitVal();
    assert(val.getNumWords() <= 2);
    const auto* raw_value = val.getRawData();
    return {raw_value[0], val.getBitWidth() <= llvm::APInt::APINT_BITS_PER_WORD ? 0 : raw_value[1]};
}

void SourceScanner::visit(const CXCursor& cursor, NamedTypeSymbol& symbol)
{
    current_.push(&symbol);
    switch (symbol.kind()) {
        case NamedTypeSymbol::Kind::Interface:
        case NamedTypeSymbol::Kind::Category:
            last_interface_decl_ = &symbol.as<TypeDeclarationSymbol>();
            break;
        default:
            break;
    }
    visit(cursor);
    current_.pop();
}

bool SourceScanner::is_fully_processed(const CXCursor& cursor)
{
    switch (clang_getCursorKind(cursor)) {
        case CXCursor_StructDecl:
        case CXCursor_UnionDecl:
        case CXCursor_EnumDecl: {
            // There can be multiple cursors of this kind for this USR.  But only after
            // processing the definition cursor the symbol is considered fully processed.
            auto cursor_usr = as_string(clang_getCursorUSR(cursor));
            if (!cursor_usr.empty()) {
                return clang_isCursorDefinition(cursor) ? !visited_symbols_.emplace(std::move(cursor_usr)).second
                                                        : visited_symbols_.find(cursor_usr) != visited_symbols_.end();
            }
            break;
        }
        case CXCursor_FunctionDecl:
        case CXCursor_ObjCInterfaceDecl:
        case CXCursor_ObjCCategoryDecl:
        case CXCursor_ObjCProtocolDecl:
        case CXCursor_ObjCPropertyDecl:
        case CXCursor_ObjCInstanceMethodDecl:
        case CXCursor_ObjCClassMethodDecl:
        case CXCursor_TypedefDecl: {
            // For interfaces, categories, and protocols, there can be only one cursor of
            // this kind and USR.  For functions, properties, and typedefs, there can be
            // multiple cursors.  In both cases, the symbol is considered fully processed
            // after the first processed cursor.
            String cursor_usr(clang_getCursorUSR(cursor));
            if (!cursor_usr.empty()) {
                return !visited_symbols_.emplace(cursor_usr.string()).second;
            }
            break;
        }
        default:
            break;
    }
    return false;
}

[[nodiscard]] static bool is_typedef_on_id_class_sel(const CXCursor& cursor, const CXType& type) noexcept
{
    // In Objective-C, 'id'/'Class'/'SEL' are built-in types that do not require any
    // declarations.  But typedefs with these names are allowed.  Actually, they are
    // just ignored.
    //
    // In later clang versions, 'clang_getCursorType' returns 'CXType_Typedef' for
    // such cursors.  Then the underlying type is either 'CXType_ObjCId',
    // 'CXType_ObjCClass', or 'CXType_ObjCSel' (the actual underlying type specified
    // in the typedef is ignored).
    //
    // Though in older clang versions, 'clang_getCursorType' returns directly either
    // 'CXType_ObjCId', 'CXType_ObjCClass', or 'CXType_ObjCSel'.
    assert(cursor.kind == CXCursor_TypedefDecl);
    if constexpr (CLANG_VERSION_MAJOR >= 22) {
        assert(type.kind == CXType_Typedef);
        auto cx_target = clang_getTypedefDeclUnderlyingType(cursor);
        assert(is_valid(cx_target));
        String name(clang_getCursorSpelling(cursor));
        auto name_view = name.string_view();
        switch (cx_target.kind) {
            case CXType_ObjCId:
                return name_view == str_id;
            case CXType_ObjCClass:
                return name_view == str_class;
            case CXType_ObjCSel:
                return name_view == str_sel;
            default:
                return false;
        }
    } else {
        switch (type.kind) {
            case CXType_ObjCId:
                assert(String(clang_getCursorSpelling(cursor)).string_view() == str_id);
                return true;
            case CXType_ObjCClass:
                assert(String(clang_getCursorSpelling(cursor)).string_view() == str_class);
                return true;
            case CXType_ObjCSel:
                assert(String(clang_getCursorSpelling(cursor)).string_view() == str_sel);
                return true;
            default: {
                assert(type.kind == CXType_Typedef);
                return false;
            }
        }
    }
}

void SourceScanner::visit_impl(const CXCursor& cursor, const CXCursor& parent)
{
    assert(is_valid(cursor));
    assert(is_valid(parent));

    const auto cursor_kind = clang_getCursorKind(cursor);

    auto fully_processed = is_fully_processed(cursor);

    if (verbosity >= LogLevel::DEBUG) {
        const auto level = this->level();
        for (std::size_t i = 0; i < level; i++) {
            std::cout << ' ';
        }

        std::cout << String(clang_getCursorKindSpelling(cursor_kind)) << ' ' << String(clang_getCursorSpelling(cursor));

        auto type = clang_getCursorType(cursor);
        if (type.kind != CXType_Invalid) {
            std::cout << " <" << String(clang_getTypeSpelling(type)) << '>';
        }

        if (clang_Cursor_isAnonymousRecordDecl(cursor)) {
            std::cout << " [anonymous]";
        }

        if (clang_Cursor_isAnonymous(cursor)) {
            std::cout << " [unnamed]";
        }

        if (fully_processed) {
            std::cout << " [visited]";
        }

        std::cout << std::endl;
    }

    if (fully_processed) {
        return;
    }

    // Ignore "unavailable" declarations.  Those include:
    //    * Unconditionally unavailable (__attribute__((unavailable)))
    //    * Unavailable on certain platforms and certain platform versions (__attribute__((availability)))
    // For correct processing, the target triple (either the default one or the one set through compiler arguments in
    // the .toml file) is expected to be correct.
    switch (clang_getCursorAvailability(cursor)) {
        case CXAvailability_Available:
        case CXAvailability_Deprecated:
            break;
        default:
            return;
    }

    switch (cursor_kind) {
        case CXCursor_TypedefDecl: {
            assert(is_on_top_level());
            assert(is_defining(cursor));
            auto type = clang_getCursorType(cursor);
            if (!is_typedef_on_id_class_sel(cursor, type)) {
                [[maybe_unused]] auto type_symbol = get_alias_type(type, Nullability::Unspecified);
            }
            break;
        }
        case CXCursor_ObjCProtocolDecl:
            assert(!current_type());
            assert(is_on_top_level());

            // Protocol declarations are funny like that (that is, protocols are not types,
            // as well as categories).
            assert(!is_valid(clang_getCursorType(cursor)));

            assert(is_defining(cursor));
            visit(cursor, get_type_declaration(cursor, NamedTypeSymbol::Kind::Protocol));
            break;
        case CXCursor_ObjCInterfaceDecl: {
            assert(!current_type());
            assert(is_on_top_level());
            assert(is_defining(clang_getCursorType(cursor), cursor));
            visit(cursor, get_type_declaration(cursor, NamedTypeSymbol::Kind::Interface));
            break;
        }
        case CXCursor_TemplateTypeParameter: {
            assert(clang_getCursorType(cursor).kind == CXType_ObjCTypeParam);
            assert(!is_on_top_level());
            auto& decl = current_type_declaration();
            assert((parent.kind == CXCursor_ObjCInterfaceDecl && decl.is(NamedTypeSymbol::Kind::Interface)) ||
                (parent.kind == CXCursor_ObjCCategoryDecl && decl.is(NamedTypeSymbol::Kind::Category)));
            assert(is_canonical(cursor));
            assert(is_defining(cursor));

            decl.add_parameter(as_string(clang_getCursorSpelling(cursor)));
            break;
        }
        case CXCursor_ObjCCategoryDecl: {
            assert(!current_type());
            assert(!is_valid(clang_getCursorType(cursor))); // Categories are not types
            assert(is_on_top_level());
            assert(is_canonical(cursor));
            assert(is_defining(cursor));

            CXCursor interface_cursor = clang_getNullCursor();
            clang_visitChildren(
                cursor,
                [](CXCursor cursor, CXCursor, CXClientData client_data) {
                    if (clang_getCursorKind(cursor) != CXCursor_ObjCClassRef) {
                        return CXChildVisit_Recurse;
                    }
                    *static_cast<CXCursor*>(client_data) = clang_getCursorReferenced(cursor);
                    return CXChildVisit_Break; // Stop visiting once found
                },
                &interface_cursor);
            assert(!clang_Cursor_isNull(interface_cursor));
            visit(cursor,
                *new CategoryDeclarationSymbol(as_string(clang_getCursorSpelling(cursor)),
                    get_type_declaration(interface_cursor, NamedTypeSymbol::Kind::Interface)));
            break;
        }
        case CXCursor_StructDecl:
        case CXCursor_UnionDecl: {
            if (clang_Cursor_isAnonymousRecordDecl(cursor)) {
                // This is an anonymous struct or union, that is, the type of an unnamed member
                // like this:
                //
                // struct T {
                //     struct {
                //         int x;
                //     };
                // };
                //
                // The members of the anonymous type are considered to be members of the
                // enclosing struct or union.  The type itself is ignored and does not go to
                // Cangjie.
                visit(cursor);
            } else {
                auto type = clang_getCursorType(cursor);
                assert(type.kind == CXType_Record);
                visit(cursor, type_like_symbol(type).symbol().as<TypeDeclarationSymbol>());
            }
            break;
        }
        case CXCursor_EnumDecl: {
            auto type = clang_getCursorType(cursor);
            assert(type.kind == CXType_Enum);
            visit(cursor, type_like_symbol(type).symbol().as<EnumDeclarationSymbol>());
            break;
        }
        case CXCursor_ObjCSuperClassRef:
            assert(!is_on_top_level());
            assert(level() == 1);
            assert(current_type_declaration().is(NamedTypeSymbol::Kind::Interface));
            assert(parent.kind == CXCursor_ObjCInterfaceDecl);
            current_type_declaration().add_base_class(
                type_like_symbol(clang_getCursorType(cursor)).symbol().as<TypeDeclarationSymbol>());
            break;
        case CXCursor_ObjCProtocolRef:
            // CXCursor_ObjCProtocolRef can mean a @protocol forward declaration
            // (at the top file level)
            if (parent.kind == CXCursor_TranslationUnit) {
                assert(is_on_top_level());
                // Protocols are not types, as well as categories.
                assert(!is_valid(clang_getCursorType(cursor)));
                get_type_declaration(cursor, NamedTypeSymbol::Kind::Protocol);
                break;
            }

            // Or a reference to a protocol implemented by the current class,
            // category, or protocol declaration.  We only care about the latter case, that
            // is, CXCursor_ObjCProtocolRef inside CXCursor_ObjCInterfaceDecl,
            // CXCursor_ObjCCategoryDecl, or CXCursor_ObjCProtocolDecl.
            switch (parent.kind) {
                case CXCursor_ObjCInterfaceDecl:
                case CXCursor_ObjCCategoryDecl:
                case CXCursor_ObjCProtocolDecl: {
                    assert(!is_on_top_level());
                    assert(level() == 1);
                    auto& type_decl = get_target_type_declaration();
                    assert(((parent.kind == CXCursor_ObjCInterfaceDecl || parent.kind == CXCursor_ObjCCategoryDecl) &&
                               type_decl.is(TypeDeclarationSymbol::Kind::Interface)) ||
                        (parent.kind == CXCursor_ObjCProtocolDecl &&
                            type_decl.is(TypeDeclarationSymbol::Kind::Protocol)));
                    const auto referenced = clang_getCursorReferenced(cursor);
                    assert(is_valid(referenced));

                    auto& base_protocol_to_add = Universe::get()
                                                     .type(TypeDeclarationSymbol::Kind::Protocol,
                                                         String(clang_getCursorSpelling(referenced)).string_view())
                                                     ->as<TypeDeclarationSymbol>();
                    auto base_protocols = type_decl.base_protocols();
                    const bool already_has_base = std::any_of(base_protocols.begin(), base_protocols.end(),
                        [&base_protocol_to_add](
                            const auto& base_protocol) { return &base_protocol.get() == &base_protocol_to_add; });
                    if (!already_has_base) {
                        type_decl.add_base_protocol(base_protocol_to_add);
                    }
                    break;
                }
                default:
                    break;
            }
            break;
        case CXCursor_ObjCInstanceMethodDecl:
            if (is_init_method(cursor)) {
                add_constructor(cursor);
            } else {
                add_member_method(cursor, clang_Cursor_isObjCOptional(cursor) ? ModifierOptional : 0);
            }
            break;
        case CXCursor_ObjCClassMethodDecl:
            add_member_method(
                cursor, clang_Cursor_isObjCOptional(cursor) ? ModifierStatic | ModifierOptional : ModifierStatic);
            break;
        case CXCursor_ObjCPropertyDecl: {
            Modifiers modifiers = 0;
            auto attributes = clang_Cursor_getObjCPropertyAttributes(cursor, 0);
            if (attributes & CXObjCPropertyAttr_class) {
                modifiers |= ModifierStatic;
            }
            if (attributes & CXObjCPropertyAttr_readonly) {
                modifiers |= ModifierReadonly;
            }
            if (clang_Cursor_isObjCOptional(cursor)) {
                modifiers |= ModifierOptional;
            }
            add_property(as_string(clang_getCursorSpelling(cursor)),
                as_string(clang_Cursor_getObjCPropertyGetterName(cursor)),
                as_string(clang_Cursor_getObjCPropertySetterName(cursor)), modifiers);
            break;
        }
        case CXCursor_ObjCIvarDecl: {
            assert(!is_on_top_level());
            assert(is_canonical(cursor));
            assert(is_defining(cursor));
            auto access_control = cursor_to_decl<clang::ObjCIvarDecl>(cursor).getCanonicalAccessControl();
            switch (access_control) {
                case clang::ObjCIvarDecl::AccessControl::Package:
                    // Currently `package` does not go to mirrors
                    break;
                case clang::ObjCIvarDecl::AccessControl::Private:
                    break;
                case clang::ObjCIvarDecl::AccessControl::Public:
                    get_target_type_declaration().add_instance_variable(
                        as_string(clang_getCursorSpelling(cursor)), type_like_symbol(clang_getCursorType(cursor)));
                    break;
                default:
                    assert(access_control == clang::ObjCIvarDecl::AccessControl::Protected);
                    get_target_type_declaration().add_instance_variable(as_string(clang_getCursorSpelling(cursor)),
                        type_like_symbol(clang_getCursorType(cursor)), ModifierProtected);
                    break;
            }
            break;
        }
        case CXCursor_FieldDecl:
            assert(!is_on_top_level());
            assert(is_canonical(cursor));
            assert(is_defining(cursor));
            current_type_declaration().add_field(as_string(clang_getCursorSpelling(cursor)),
                type_like_symbol(clang_getCursorType(cursor)), clang_Cursor_isBitField(cursor) ? ModifierBitField : 0);
            break;
        case CXCursor_EnumConstantDecl:
            assert(!is_on_top_level());
            assert(is_canonical(cursor));
            assert(is_defining(cursor));
            current_type()->as<EnumDeclarationSymbol>().add_constant(
                as_string(clang_getCursorSpelling(cursor)), get_enum_constant_value(cursor));
            break;
        case CXCursor_FunctionDecl:
            if (clang_getCursorLinkage(cursor) != CXLinkage_Internal) {
                add_top_level_function(cursor);
            }
            break;
        case CXCursor_VarDecl:
            // We don't support variables (generic C interop) at the moment.
            // It makes sense to consider special-casing static const variables, like:
            // static const NSLayoutPriority NSLayoutPriorityDefaultHigh = 750.0;
            break;
        case CXCursor_ObjCImplementationDecl:
        case CXCursor_CompoundStmt:
            // Ignore @implementation and function bodies
            break;
        default:
            break;
    }
}

class TranslationUnit {
public:
    TranslationUnit(CXIndex index, const std::string& file, const std::vector<const char*>& args)
        : tu_(clang_parseTranslationUnit(index, file.c_str(), args.data(), static_cast<int>(args.size()), nullptr, 0,
              CXTranslationUnit_KeepGoing | CXTranslationUnit_VisitImplicitAttributes |
                  CXTranslationUnit_IncludeAttributedTypes))
    {
    }

    ~TranslationUnit()
    {
        clang_disposeTranslationUnit(tu_);
    }

    operator CXTranslationUnit() const noexcept
    {
        return tu_;
    }

private:
    const CXTranslationUnit tu_;
};

[[nodiscard]] static bool parse_source(
    CXIndex index, const std::string& file, std::vector<const char*>& args, SourceScanner& visitor)
{
    assert(!file.empty());
    TranslationUnit tu(index, file, args);
    if (!tu) {
        return false;
    }
    auto numDiagnostics = clang_getNumDiagnostics(tu);
    for (unsigned i = 0; i < numDiagnostics; ++i) {
        switch (clang_getDiagnosticSeverity(clang_getDiagnostic(tu, i))) {
            case CXDiagnostic_Error:
            case CXDiagnostic_Fatal:
                return false;
            default:
                break;
        }
    }

    auto root = clang_getTranslationUnitCursor(tu);
    if (!Universe::created()) {
        const auto& context = cursor_to_decl<clang::Decl>(root).getASTContext();
        Universe::create(context.getCharWidth(), context.getTypeSize(context.BoolTy));
    }
    visitor.visit(root);
    return true;
}

void ClangSessionImpl::parse_sources(const std::vector<std::string>& files, const std::vector<std::string>& arguments)
{
    std::vector args = {
        "-xobjective-c",
        "-fobjc-nonfragile-abi", // Required by GNUstep built for non-fragile ABI
        "-fobjc-arc",            // Prevents adding low-level staff like retain/release/NSAutoreleasePool
        "-fblocks"               // Required by GNUstep on Windows if blocks are processed
    };

    for (auto&& argument : arguments) {
        args.push_back(argument.c_str());
    }

    auto all_file_names_are_empty = true;
    for (auto&& file : files) {
        if (!file.empty()) {
            all_file_names_are_empty = false;
            if (!parse_source(index_, file, args, scanner_)) {
                fatal("Parsing failed because of compiler errors");
            }
        }
    }
    if (all_file_names_are_empty) {
        fatal("No input files");
    }
}

} // namespace objcgen
