#include "rules_commands.hpp"
#include "agenttrace/rules.hpp"
#include "agenttrace/models.hpp"
#include "agenttrace/store.hpp"
#include "agenttrace/core.hpp"
#include "agenttrace/exporter.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <filesystem>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
namespace {
namespace fs=std::filesystem;
namespace rr=agenttrace::rules;
using J=nlohmann::json;
struct Options {
    std::string action,token,batch,text;
    fs::path state,db;
    std::vector<fs::path> project,global,targets,readonly,fragments;
    bool confirm=false,empty=false;
};
Options parse(const std::vector<std::string>& args) {
    if(args.empty())throw std::invalid_argument("rules requires discover|plan|apply|restore|recover");
    Options o;o.action=args.front();
    if(!std::set<std::string>{"discover","plan","apply","restore","recover"}.count(o.action))throw std::invalid_argument("UNKNOWN_RULES_ACTION");
    for(std::size_t i=1;i<args.size();++i) {
        const auto& key=args[i];
        if(key=="--confirm"){if(o.confirm)throw std::invalid_argument("DUPLICATE_CONFIRM");o.confirm=true;continue;}
        if(key=="--empty"){o.empty=true;continue;}
        if(i+1>=args.size())throw std::invalid_argument("MISSING_RULES_OPTION_VALUE");
        const auto value=args[++i];
        if(value.empty())throw std::invalid_argument("EMPTY_RULES_ARGUMENT");
        if(key=="--root"||key=="--project-root")o.project.push_back(fs::u8path(value));
        else if(key=="--global-root")o.global.push_back(fs::u8path(value));
        else if(key=="--target")o.targets.push_back(fs::u8path(value));
        else if(key=="--source-root")o.readonly.push_back(fs::u8path(value));
        else if(key=="--fragment")o.fragments.push_back(fs::u8path(value));
        else if(key=="--state-dir"){if(!o.state.empty())throw std::invalid_argument("DUPLICATE_STATE_DIR");o.state=fs::u8path(value);}
        else if(key=="--db"){if(!o.db.empty())throw std::invalid_argument("DUPLICATE_DB");o.db=fs::u8path(value);}
        else if(key=="--plan-token"){if(!o.token.empty())throw std::invalid_argument("DUPLICATE_PLAN_TOKEN");o.token=value;}
        else if(key=="--batch"){if(!o.batch.empty())throw std::invalid_argument("DUPLICATE_BATCH");o.batch=value;}
        else if(key=="--text"){if(!o.text.empty())throw std::invalid_argument("DUPLICATE_TEXT");o.text=value;}
        else throw std::invalid_argument("UNKNOWN_RULES_OPTION: "+key);
    }
    if((o.action=="apply"||o.action=="restore")&&o.confirm&&o.token.empty())throw std::invalid_argument("EXACT_PREVIEW_TOKEN_REQUIRED");
    if(o.action=="apply"&&(!o.confirm||o.token.empty()))throw std::invalid_argument("rules apply requires --plan-token and --confirm");
    if(o.action=="restore"&&o.batch.empty())throw std::invalid_argument("rules restore requires --batch");
    if(o.action=="plan"&&(o.targets.empty()||(o.fragments.empty()&&o.text.empty()&&!o.empty)))throw std::invalid_argument("rules plan requires --target and --fragment/--text/--empty");
    if((o.action=="discover"||o.action=="plan")&&o.project.empty()&&o.global.empty())throw std::invalid_argument("EXPLICIT_RULE_ROOT_REQUIRED");
    if(o.action!="apply"&&o.action!="restore"&&o.confirm)throw std::invalid_argument("UNEXPECTED_CONFIRM");
    if((o.action=="apply"||o.action=="recover"||o.action=="restore")&&
       (!o.project.empty()||!o.global.empty()||!o.targets.empty()||!o.fragments.empty()||!o.text.empty()||o.empty))
        throw std::invalid_argument("CONFIRM_USES_CACHED_PLAN_ONLY");
    if(!o.token.empty()&&(o.token.size()!=64||!std::all_of(o.token.begin(),o.token.end(),[](char c){return (c>='0'&&c<='9')||(c>='a'&&c<='f');})))
        throw std::invalid_argument("INVALID_PLAN_TOKEN");
    return o;
}
J encode(const rr::SyncPlan& plan) {
    J j={{"format","AgentTraceRulePreview"},{"version",1},{"valid",plan.valid},{"plan_token",plan.plan_token},
         {"plan_sha256",plan.plan_sha256},{"source_batch_id",plan.source_batch_id},{"files",J::array()},
         {"read_only_roots",J::array()},{"authorized_target_paths",J::array()}};
    for(const auto& p:plan.read_only_roots)j["read_only_roots"].push_back(p.u8string());
    for(const auto& p:plan.authorized_target_paths)j["authorized_target_paths"].push_back(p.u8string());
    for(const auto& p:plan.rule_exceptions)j["rule_exceptions"].push_back(p.u8string());
    for(const auto& f:plan.files)j["files"].push_back({{"path",f.path.u8string()},{"before_exists",f.before_exists},{"after_exists",f.after_exists},
        {"before_bytes",f.before_bytes},{"after_bytes",f.after_bytes},{"before_sha256",f.before_sha256},{"after_sha256",f.after_sha256},
        {"diff",f.diff},{"diagnostic",f.diagnostic}});
    return j;
}
rr::SyncPlan decode(const J& j) {
    if(j.at("format")!="AgentTraceRulePreview"||j.at("version")!=1)throw std::invalid_argument("INVALID_CACHED_RULE_PLAN");
    rr::SyncPlan p;p.valid=j.at("valid");p.plan_token=j.at("plan_token");p.plan_sha256=j.at("plan_sha256");p.source_batch_id=j.at("source_batch_id");
    for(const auto& root:j.at("read_only_roots"))p.read_only_roots.push_back(fs::u8path(root.get<std::string>()));
    for(const auto& path:j.at("authorized_target_paths"))p.authorized_target_paths.push_back(fs::u8path(path.get<std::string>()));
    for(const auto& path:j.value("rule_exceptions",J::array()))p.rule_exceptions.push_back(fs::u8path(path.get<std::string>()));
    for(const auto& f:j.at("files")) {
        rr::FileChange c;c.path=fs::u8path(f.at("path").get<std::string>());c.before_exists=f.at("before_exists");c.after_exists=f.at("after_exists");
        c.before_bytes=f.at("before_bytes");c.after_bytes=f.at("after_bytes");c.before_sha256=f.at("before_sha256");c.after_sha256=f.at("after_sha256");
        c.diff=f.at("diff");c.diagnostic=f.at("diagnostic");p.files.push_back(std::move(c));
    }
    return p;
}
void preview(const rr::SyncPlan& p,const fs::path& cache,const std::vector<fs::path>& protected_roots) {
    if(!p.valid)throw std::runtime_error("RULE_PLAN_REFUSED: "+(p.diagnostics.empty()?std::string("invalid plan"):p.diagnostics.front()));
    rr::save_state_document(cache,p.plan_token+".json",encode(p).dump(2)+"\n",protected_roots);
    for(const auto& file:p.files)std::cout<<"target="<<file.path.u8string()<<"\nbefore_sha256="<<file.before_sha256<<"\nafter_sha256="<<file.after_sha256<<"\n"<<file.diff;
    std::cout<<"changed_files="<<p.files.size()<<"\nplan_token="<<p.plan_token<<"\n";
}
}
int run_rules_cli(const std::vector<std::string>& args) {
    auto o=parse(args);
    const auto default_state=o.db.empty()?agenttrace::default_data_directory():fs::absolute(o.db).parent_path();
    const auto state=fs::absolute(o.state.empty()?default_state:o.state).lexically_normal();
    const auto db=o.db.empty()?state/"index.sqlite3":fs::absolute(o.db).lexically_normal();
    agenttrace::ProtectedRoots protection;protection.state_roots={state,db.parent_path()};protection.source_roots=o.readonly;
    for(auto& p:o.project){p=fs::absolute(p).lexically_normal();agenttrace::validate_no_links(p);protection.rule_roots.push_back(p);}
    for(auto& p:o.global){p=fs::absolute(p).lexically_normal();agenttrace::validate_no_links(p);protection.rule_roots.push_back(p);}
    for(auto& p:protection.source_roots){p=fs::absolute(p).lexically_normal();agenttrace::validate_no_links(p,true);}
    agenttrace::validate_no_links(db,true);
    if(fs::exists(fs::symlink_status(db)))protection=agenttrace::Store::inspect_protected_roots(db,protection);
    agenttrace::validate_state_path(state/"rules"/"state-check.json",protection);
    auto protected_roots=protection.source_roots;
    protected_roots.insert(protected_roots.end(),protection.workspace_roots.begin(),protection.workspace_roots.end());
    rr::RuleSync engine(state/"rules",protected_roots);const auto cache=state/"rules"/"cli-plans";
    if(o.action=="discover"||o.action=="plan") {
        rr::DiscoveryOptions d;d.project_roots=o.project;d.global_roots=o.global;d.read_only_roots=protected_roots;
        for(auto& p:o.targets) {
            if(!p.is_absolute())throw std::invalid_argument("RULE_TARGET_MUST_BE_ABSOLUTE");
            agenttrace::validate_no_links(p,true);
            if(p.parent_path().filename()==".clinerules")d.selected_clinerules.push_back(fs::path(".clinerules")/p.filename());
            if(p.parent_path().filename()=="rules"&&p.parent_path().parent_path().filename()==".qoder")
                d.selected_qoder_rules.push_back(fs::path(".qoder/rules")/p.filename());
        }
        std::vector<rr::RuleFragment> fragments;
        for(std::size_t i=0;i<o.fragments.size();++i) {
            agenttrace::ReadOnlyFile input(o.fragments[i]);if(input.size()>8*1024*1024)throw std::invalid_argument("RULE_FRAGMENT_TOO_LARGE");
            auto text=input.read(0,static_cast<std::size_t>(input.size()));input.verify_unchanged();
            fragments.push_back({"fragment-"+std::to_string(i),std::move(text),static_cast<int>(i)});
        }
        if(!o.text.empty())fragments.push_back({"inline",o.text,static_cast<int>(fragments.size())});
        if(o.action=="discover") {
            for(const auto& file:rr::discover_rules(d,fragments))std::cout<<"target="<<file.path.u8string()<<"\texists="<<file.exists<<"\twritable="<<file.writable<<"\tmanaged="<<file.managed<<"\t"<<rr::to_string(file.status)<<"\t"<<file.diagnostic<<"\n";
        } else {d.selected_target_paths=o.targets;preview(rr::make_sync_plan(d,fragments),cache,protected_roots);}
        return 0;
    }
    if(o.action=="recover") {
        bool conflict=false;for(const auto& r:engine.recover_interrupted_batches()) {
            std::cout<<"batch="<<r.batch_id<<" recovered="<<r.recovered<<" conflict="<<r.conflict<<" "<<agenttrace::redact(r.diagnostic)<<"\n";conflict|=r.conflict;
        }return conflict?1:0;
    }
    if(o.action=="restore"&&!o.confirm) {preview(engine.preview_restore_batch(o.batch),cache,protected_roots);return 0;}
    const auto plan=decode(J::parse(rr::read_state_document(cache,o.token+".json")));
    if(plan.plan_token!=o.token)throw std::invalid_argument("CACHED_PLAN_TOKEN_MISMATCH");
    if(o.action=="apply"&&!plan.source_batch_id.empty())throw std::invalid_argument("RESTORE_TOKEN_REQUIRES_RULES_RESTORE: use rules restore --batch");
    if(o.action=="restore"&&plan.source_batch_id!=o.batch)throw std::invalid_argument("RESTORE_BATCH_TOKEN_MISMATCH");
    rr::ApplyOptions apply;apply.confirmed=true;apply.expected_plan_token=o.token;
    const auto result=o.action=="restore"?engine.restore_batch(o.batch,plan,apply):engine.apply(plan,apply);
    std::cout<<"success="<<result.success<<" conflict="<<result.conflict<<" rolled_back="<<result.rolled_back<<"\nbatch_id="<<result.batch_id<<"\n"<<agenttrace::redact(result.diagnostic)<<"\n";
    return result.success?0:1;
}
