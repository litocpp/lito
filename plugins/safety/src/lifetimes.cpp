module safety;

import std;
import safety.ffi.clang;
import :borrow;
import :borrow_escape;
import :lifetimes;

namespace safety_plugin
{
namespace
{

using Attribute = clang::AnnotateAttr;

auto diagnose(clang::Sema* sema, clang::SourceLocation location, llvm::StringRef message) -> void {
    if (sema != nullptr)
        sema->getDiagnostics().Report(location, clang::diag::err_fe_backend_plugin) << message;
}

auto annotation(const clang::Decl& declaration, llvm::StringRef name, clang::Sema* sema = nullptr)
    -> const Attribute* {
    const Attribute* result = nullptr;
    for (const auto* attr : declaration.specific_attrs<Attribute>()) {
        if (attr->isInherited() || attr->getAnnotation() != name) continue;
        if (result != nullptr) {
            diagnose(sema, attr->getLocation(), "safety: duplicate lifetime annotation");
            break;
        }
        result = attr;
    }
    return result;
}

auto names(const Attribute* annotation) -> std::vector<std::string> {
    std::vector<std::string> result;
    if (! annotation) return result;
    for (const auto* arg : annotation->args()) {
        if (const auto* constant = llvm::dyn_cast<clang::ConstantExpr>(arg))
            arg = constant->getSubExpr();
        const auto* literal = llvm::dyn_cast<clang::StringLiteral>(arg->IgnoreParenImpCasts());
        if (! literal || ! literal->isOrdinary()) return {};
        result.push_back(literal->getString().str());
    }
    return result;
}

auto contract_declaration(const clang::FunctionDecl& function) -> const clang::FunctionDecl* {
    const auto* first = function.getCanonicalDecl();
    if (annotation(*first, lifetimes_annotation)) return first;
    const auto* pattern = function.getTemplateInstantiationPattern();
    if (pattern && pattern != &function && pattern->getNumParams() == function.getNumParams() &&
        annotation(*pattern->getCanonicalDecl(), lifetimes_annotation))
        return pattern->getCanonicalDecl();
    return nullptr;
}

auto resolve(const clang::FunctionDecl& function,
             const Attribute&           attribute,
             clang::Sema*               sema = nullptr) -> std::vector<LifetimeBinding> {
    const auto fail = [&](llvm::StringRef message) {
        diagnose(sema, attribute.getLocation(), message);
        return std::vector<LifetimeBinding> {};
    };
    const auto* method      = llvm::dyn_cast<clang::CXXMethodDecl>(&function);
    const auto  constructor = llvm::isa<clang::CXXConstructorDecl>(function);
    const auto  receiver    = method && method->isImplicitObjectMemberFunction() && ! constructor;
    const auto  result =
        constructor ? method->getThisType()->getPointeeType() : function.getReturnType();
    const auto targets = lifetime_params(result);
    const auto sources = receiver ? lifetime_params(method->getThisType()->getPointeeType())
                                  : std::vector<std::string> {};
    const auto args    = names(&attribute);
    if (args.empty() || args.size() % 2 != 0)
        return fail("safety: lifetimes requires target = source bindings");
    std::vector<LifetimeBinding> bindings;
    for (std::size_t i = 0; i < args.size(); i += 2) {
        const auto&     target = args[i];
        const auto&     source = args[i + 1];
        LifetimeBinding binding;
        if (target == "return") {
            if (constructor || args.size() != 2 || ! targets.empty())
                return fail("safety: return requires a single unnamed result lifetime");
            if (! result->isDependentType() && ! may_carry_borrow(function.getASTContext(), result))
                return fail("safety: lifetime result cannot carry a borrow");
        } else {
            if (! result->isDependentType() && ! llvm::is_contained(targets, target))
                return fail("safety: unknown lifetime target");
            if (std::ranges::find(bindings, target, &LifetimeBinding::target) != bindings.end())
                return fail("safety: duplicate lifetime target");
            binding.target = target;
        }
        if (source == "this") {
            if (! receiver) return fail("safety: lifetime source requires a receiver");
        } else {
            const clang::ParmVarDecl* parameter = nullptr;
            for (const auto* p : function.parameters())
                if (p->getName() == source) parameter = p;
            const auto group = llvm::is_contained(sources, source);
            if (parameter && group) return fail("safety: ambiguous lifetime source");
            if (parameter) {
                const auto type = parameter->getType();
                if (! type->isDependentType() && ! may_carry_borrow(function.getASTContext(), type))
                    return fail("safety: lifetime source cannot carry a borrow");
                binding.source = static_cast<int>(parameter->getFunctionScopeIndex());
            } else if (group) {
                binding.lifetime = source;
            } else {
                return fail("safety: unknown lifetime source");
            }
        }
        bindings.push_back(std::move(binding));
    }
    if (! targets.empty() && bindings.size() != targets.size())
        return fail("safety: missing lifetime target");
    std::ranges::sort(bindings);
    return bindings;
}

auto validate_record(const clang::CXXRecordDecl& record, clang::Sema& sema) -> void {
    const auto* attr   = annotation(record, lifetimes_annotation, &sema);
    const auto* first  = annotation(*record.getCanonicalDecl(), lifetimes_annotation);
    const auto  params = names(first);
    if (attr && attr != first && names(attr) != params) {
        diagnose(&sema,
                 attr->getLocation(),
                 "safety: lifetime parameters conflict with the first declaration");
        return;
    }
    if (attr && attr == first &&
        std::set<std::string>(params.begin(), params.end()).size() != params.size()) {
        diagnose(&sema, attr->getLocation(), "safety: duplicate lifetime parameter");
        return;
    }
    if (! record.isThisDeclarationADefinition()) return;
    auto       unused = params;
    const auto errors = sema.getDiagnostics().getNumErrors();
    for (const auto* field : record.fields()) {
        const auto* group = annotation(*field, lifetime_annotation, &sema);
        if (! group && params.empty()) continue;
        const auto type = field->getType();
        const auto name = field_lifetime(*field);
        if (group && ! llvm::is_contained(params, name)) {
            diagnose(&sema, group->getLocation(), "safety: unknown field lifetime");
            continue;
        }
        std::erase(unused, name);
        if (type->isDependentType()) continue;
        const auto carries = may_carry_borrow(record.getASTContext(), type);
        if (carries && ! group)
            diagnose(&sema, field->getLocation(), "safety: borrowing field requires a lifetime");
        if (! carries && group)
            diagnose(&sema, group->getLocation(), "safety: lifetime field cannot carry a borrow");
    }
    if (! unused.empty() && errors == sema.getDiagnostics().getNumErrors())
        diagnose(&sema, record.getLocation(), "safety: lifetime parameter has no borrowing field");
}

} // namespace

auto lifetime_params(clang::QualType type) -> std::vector<std::string> {
    return names(type_annotation(type, lifetimes_annotation));
}

auto field_lifetime(const clang::FieldDecl& field) -> std::string {
    const auto args = names(annotation(field, lifetime_annotation));
    return args.size() == 1 ? args.front() : std::string {};
}

auto has_lifetime_contract(const clang::FunctionDecl& function) -> bool {
    return contract_declaration(function) != nullptr;
}

auto lifetime_bindings(const clang::FunctionDecl& function) -> std::vector<LifetimeBinding> {
    const auto* declaration = contract_declaration(function);
    if (! declaration) return {};
    return resolve(*declaration, *annotation(*declaration, lifetimes_annotation));
}

auto lifetime_captures(const clang::FunctionDecl& function) -> std::vector<LifetimeCapture> {
    using Capture = clang::LifetimeCaptureByAttr;
    std::vector<LifetimeCapture> captures;
    const auto*                  method   = llvm::dyn_cast<clang::CXXMethodDecl>(&function);
    const auto                   receiver = method && method->isImplicitObjectMemberFunction();
    const auto                   append   = [&](int source, const Capture& attr) {
        if (attr.isImplicit()) return;
        for (const auto index : attr.params()) {
            int target;
            if (index == Capture::Global)
                target = capture_global;
            else if (index == Capture::Unknown)
                target = capture_unknown;
            else {
                // Clang reserves slot zero for this only on implicit object members.
                if (index < 0) continue;
                target = index - static_cast<int>(receiver);
                if (target >= static_cast<int>(function.getNumParams())) continue;
            }
            const LifetimeCapture capture { source, target };
            if (! llvm::is_contained(captures, capture)) captures.push_back(capture);
        }
    };
    const auto read = [&](const clang::FunctionDecl& declaration) {
        for (const auto* parameter : declaration.parameters())
            for (const auto* attr : parameter->specific_attrs<Capture>())
                append(static_cast<int>(parameter->getFunctionScopeIndex()), *attr);
        if (! receiver || ! declaration.getTypeSourceInfo()) return;
        auto location = declaration.getTypeSourceInfo()->getTypeLoc();
        while (auto attributed = location.getAsAdjusted<clang::AttributedTypeLoc>()) {
            if (const auto* attr = attributed.getAttrAs<Capture>()) append(-1, *attr);
            location = attributed.getModifiedLoc();
        }
    };
    for (const auto* declaration : function.redecls()) read(*declaration);
    if (const auto* pattern = function.getTemplateInstantiationPattern();
        pattern && pattern != &function && pattern->getNumParams() == function.getNumParams())
        for (const auto* declaration : pattern->redecls()) read(*declaration);
    return captures;
}

auto validate_lifetimes(const clang::Decl& declaration, clang::Sema& sema) -> void {
    if (const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(&declaration))
        return validate_record(*record, sema);
    const auto* function = llvm::dyn_cast<clang::FunctionDecl>(&declaration);
    if (! function) return;
    const auto* attr = annotation(*function, lifetimes_annotation, &sema);
    if (! attr) return;
    const auto current = resolve(*function, *attr, &sema);
    if (current.empty() || function->isFirstDecl()) return;
    if (current != lifetime_bindings(*function))
        diagnose(&sema,
                 attr->getLocation(),
                 "safety: lifetime contract conflicts with the first declaration");
}

} // namespace safety_plugin
