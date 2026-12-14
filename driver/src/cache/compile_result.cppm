export module lito.driver:cache.compile_result;

import rstd;

using namespace rstd::prelude;

export namespace lito
{

enum class SharedCacheLookup : rstd::size_t
{
    Disabled,
    Unsupported,
    EvidenceUnavailable,
    IdentityUnavailable,
    Miss,
    Hit,
    Failed,
    InputsChanged,
    Count,
};

enum class SharedCachePublication : rstd::size_t
{
    NotAttempted,
    DepfileUnavailable,
    DependenciesUnverified,
    EvidenceUnavailable,
    Published,
    AlreadyPresent,
    Failed,
    InputsChanged,
    Count,
};

struct CompileOutputDigests {
    Option<String>                              object_digest;
    Option<String>                              bmi_digest;
    Option<String>                              bmi_sha256;
    rstd::collections::BTreeMap<String, String> plugin_digests =
        rstd::collections::BTreeMap<String, String>::make();
};

struct SharedCompileCacheExecution {
    SharedCacheLookup            lookup { SharedCacheLookup::Disabled };
    SharedCachePublication       publication { SharedCachePublication::NotAttempted };
    Option<CompileOutputDigests> outputs;
    u64                          restored_bytes {};
    rstd::time::Duration         restore_time;
    rstd::time::Duration         lock_wait;
    Option<String>               diagnostic;
};

} // namespace lito
