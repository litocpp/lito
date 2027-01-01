module safety:operations;

import std;
import lito.plugin;

namespace safety_plugin
{

enum class LifetimeCall
{
    None,
    Address,
    Construct,
    Destroy,
    Launder,
    Start,
    BitCast,
    CopyBytes,
    FillBytes,
    FillValue,
    SlotMake,
    SlotAddress,
    SlotWrite,
    SlotRead,
    SlotBorrow,
    SlotConsume,
};

auto lifetime_call(const clang::FunctionDecl*) -> LifetimeCall;
auto requires_unsafe_memory_call(const clang::FunctionDecl&) -> bool;
auto safe_bit_cast(const clang::ASTContext&, clang::QualType, clang::QualType) -> bool;
auto constant_size(const clang::FunctionDecl&, const clang::Expr*) -> std::optional<std::uint64_t>;
auto unrestricted_bits(const clang::ASTContext&, clang::QualType) -> bool;
auto slot_type(clang::QualType) -> clang::QualType;

struct ByteOperands {
    unsigned destination                                   = 0;
    unsigned source                                        = 1;
    unsigned count                                         = 2;
    unsigned capacity                                      = ~0u;
    auto     operator==(const ByteOperands&) const -> bool = default;
};

enum class SequenceCall
{
    None,
    Empty,
    WithCapacity,
    Borrow,
    Push,
    ReserveAdditional,
    ReserveTotal,
    Clear,
    Truncate,
    Pop
};

enum class RangeCall
{
    None,
    Subrange,
    Split,
    Part,
    Disjoint
};

struct FunctionOperation {
    LifetimeCall    lifetime {};
    ByteOperands    bytes {};
    bool            requires_unsafe {};
    bool            returns_destination {};
    SequenceCall    sequence {};
    unsigned        argument {};
    llvm::StringRef error {};
    RangeCall       range {};
    unsigned        second {};
    auto            operator==(const FunctionOperation&) const -> bool = default;
};

class OperationTable {
    OperationTable*                                                   previous_;
    std::unordered_map<const clang::FunctionDecl*, FunctionOperation> functions_;

public:
    OperationTable();
    ~OperationTable();
    OperationTable(const OperationTable&) = delete;
    friend auto operation_for(const clang::FunctionDecl*) -> FunctionOperation;
};

auto is_sequence(const clang::CXXRecordDecl*) -> bool;
auto annotation_error(const clang::Decl&, const clang::AnnotateAttr&) -> llvm::StringRef;
auto operation_for(const clang::FunctionDecl*) -> FunctionOperation;

} // namespace safety_plugin
