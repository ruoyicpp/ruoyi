#include "provisioner.h"
#include "sqlite_provisioner.h"
#include "../common/json.h"
#include "../common/schema_plan.h"

#include <openssl/evp.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <regex>
#include <set>
#include <stdexcept>
#include <utility>

#ifndef _WIN32
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#ifdef HAVE_LIBPQ
#include <libpq-fe.h>
#endif
#ifdef HAVE_MARIADB
#include <mysql.h>
#endif
#if defined(HAVE_MONGOC) || defined(HAVE_LIBMONGOC)
#include <mongoc/mongoc.h>
#endif

namespace plugindb {
namespace {
using V = ryjson::Value;
using T = V::Type;
void need(bool b, const std::string& e) { if (!b) throw std::runtime_error(e); }
std::string digest(const std::string& s) {
    unsigned char out[EVP_MAX_MD_SIZE]; unsigned n = 0;
    need(EVP_Digest(s.data(), s.size(), out, &n, EVP_sha256(), nullptr) == 1 && n == 32,
         "SHA256 unavailable");
    static const char* h = "0123456789abcdef";
    std::string r; for (unsigned i=0; i<n; ++i) { r += h[out[i]>>4]; r += h[out[i]&15]; }
    return r;
}
std::string framed(const std::vector<std::string>& parts) {
    std::string r; for (const auto& s: parts) r += std::to_string(s.size()) + ":" + s;
    return r;
}
bool ident(const std::string& s, size_t limit=63) {
    if (s.empty() || s.size()>limit || s[0]<'a' || s[0]>'z') return false;
    for (char c:s) if (!((c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='_')) return false;
    return true;
}
void text(const std::string& s) {
    // ASCII-only outside PostgreSQL: no ambiguous encodings, NUL or SQL modes.
    for (unsigned char c:s) need(c>=32 && c<127, "non-ASCII/control text unsupported");
}
// Strict bounded JSON parser; ryjson's permissive number parser is not a gate.
class Reader {
    const std::string& s; size_t p=0;
    void ws() { while(p<s.size() && (s[p]==' '||s[p]=='\n'||s[p]=='\t'||s[p]=='\r')) ++p; }
    bool eat(char c) { ws(); if(p<s.size()&&s[p]==c) {++p; return true;} return false; }
    std::string str() {
        ws(); size_t start=p; need(p<s.size()&&s[p++]=='"', "expected string");
        bool end=false; while(p<s.size()) { char c=s[p++]; if(c=='"'){end=true;break;}
            if(c=='\\') {need(p<s.size(),"truncated escape"); ++p;} }
        V v; need(end&&ryjson::parse(s.substr(start,p-start),v)&&v.isString(),"invalid string");
        text(v.str); return v.str;
    }
    V value(unsigned depth) {
        ws(); need(p<s.size()&&depth<=32,"invalid/deep JSON"); char c=s[p];
        if(c=='{'||c=='[') {
            ++p; bool obj=c=='{'; char close=obj?'}':']'; V v=obj?V::makeObject():V::makeArray();
            std::set<std::string> seen; if(eat(close)) return v;
            do { std::string k; if(obj) { k=str(); need(seen.insert(k).second,"duplicate JSON key"); need(eat(':'),"missing colon"); }
                V x=value(depth+1); if(obj) v.obj.emplace_back(k,std::move(x)); else v.arr.push_back(std::move(x));
                if(eat(close)) return v; need(eat(','),"missing comma"); } while(true);
        }
        if(c=='"') return V::makeString(str());
        size_t start=p; while(p<s.size() && s[p]!=','&&s[p]!=']'&&s[p]!='}'&&s[p]!=' '&&s[p]!='\n'&&s[p]!='\t'&&s[p]!='\r') ++p;
        std::string token=s.substr(start,p-start); V v;
        static const std::regex number("-?(0|[1-9][0-9]*)(\\.[0-9]+)?([eE][+-]?[0-9]+)?");
        need(token=="true"||token=="false"||token=="null"||std::regex_match(token,number),"invalid JSON scalar");
        need(ryjson::parse(token,v)&&(!v.isNumber()||std::isfinite(v.num)),"invalid number"); return v;
    }
public:
    explicit Reader(const std::string& raw):s(raw) {}
    V parse() { need(s.size()<=256*1024,"JSON exceeds 256 KiB"); V v=value(0); ws(); need(p==s.size(),"trailing JSON"); return v; }
};
const V& field(const V& v,const char* k,T t) {
    const V* x=v.find(k); need(x&&x->type==t,std::string("missing/invalid ")+k); return *x;
}
void fields(const V& v,std::initializer_list<const char*> keys) {
    need(v.isObject(),"expected object"); for(const auto& x:v.obj) {
        bool ok=false; for(const char* k:keys) if(x.first==k) ok=true;
        need(ok,"unsupported field: "+x.first);
    }
}
bool flag(const V& v,const char* k) {
    const V* x=v.find(k); need(!x||x->type==T::Bool,std::string("invalid boolean: ")+k); return x&&x->b;
}
std::string qi(const std::string& s) { return "\""+s+"\""; }
std::string mi(const std::string& s) { return "`"+s+"`"; }
std::string mysqlDefault(const V& v) {
    if(v.type==T::Null) return "NULL";
    if(v.type==T::Bool) return v.b?"1":"0";
    if(v.isNumber()) { need(std::floor(v.num)==v.num&&std::fabs(v.num)<=9007199254740991.0,"only exact integer defaults supported"); return ryjson::dump(v); }
    need(v.isString(),"default expressions forbidden");
    // No backslashes, even when NO_BACKSLASH_ESCAPES is disabled by a server.
    need(v.str.find('\\')==std::string::npos,"backslash default forbidden");
    std::string r="'"; for(char c:v.str) { if(c=='\'') r+='\''; r+=c; } return r+"'";
}
bool mysqlType(const std::string& s) {
    static const std::set<std::string> exact={"bigint","integer","smallint","boolean","date","datetime","timestamp","text","double"};
    if(exact.count(s)) return true;
    std::smatch m; static const std::regex vc("varchar\\(([1-9][0-9]{0,3})\\)"), dec("decimal\\(([1-9][0-9]?),([0-9]{1,2})\\)");
    if(std::regex_match(s,m,vc)) return std::stoi(m[1])<=4096;
    return std::regex_match(s,m,dec)&&std::stoi(m[1])<=38&&std::stoi(m[2])<=std::stoi(m[1]);
}
void validator(const V& v,unsigned depth=0) {
    need(depth<=1,"nested validators unsupported");
    fields(v,{"bsonType","required","properties","additionalProperties"});
    const auto& type=field(v,"bsonType",T::String).str;
    static const std::set<std::string> types={"string","bool","int","long","double","decimal","date","objectId"};
    need(depth==0?type=="object":types.count(type)!=0,"unsupported bsonType");
    if(depth) need(v.obj.size()==1,"scalar validator only accepts bsonType");
    const V* props=v.find("properties"); std::set<std::string> names;
    if(props) {need(props->isObject()&&props->obj.size()<=128,"invalid properties");
        for(const auto& kv:props->obj) { need(ident(kv.first),"unsafe validator field"); names.insert(kv.first); validator(kv.second,depth+1); } }
    if(const V* req=v.find("required")) { need(req->isArray(),"invalid required"); std::set<std::string> seen;
        for(const V& x:req->arr) need(x.isString()&&names.count(x.str)&&seen.insert(x.str).second,"invalid required field"); }
    if(v.find("additionalProperties")) (void)flag(v,"additionalProperties");
}
void validTls(const ConnectionConfig& c) {
    for(const auto* s:{&c.tls_ca_file,&c.tls_cert_file,&c.tls_key_file})
        need(s->find('\0')==std::string::npos,"NUL in TLS configuration");
    if(!c.tls_required) {
        need(c.tls_ca_file.empty()&&c.tls_cert_file.empty()&&c.tls_key_file.empty(),
             "TLS files require tls_required=true");
        return;
    }
    need(!c.tls_ca_file.empty(),"TLS required: explicit tls_ca_file is required (including local endpoints)");
    if(c.backend==PostgreSQL)
        need(c.host.find('/')==std::string::npos&&c.host.find('@')==std::string::npos,
             "TLS required: PostgreSQL Unix sockets are not supported");
    if(c.backend==MongoDB) {
        // libmongoc requires a combined certificate/private-key PEM, not two files.
        need(c.tls_key_file.empty()||(!c.tls_cert_file.empty()&&c.tls_key_file==c.tls_cert_file),
             "MongoDB TLS requires a combined certificate/private-key PEM in tls_cert_file; separate key files are unsupported");
    } else need(c.tls_cert_file.empty()==c.tls_key_file.empty(),
                "TLS client certificate and key must both be configured");
}
void validConnection(const ConnectionConfig& c) {
    need(c.port>0&&c.port<=65535&&c.timeout_ms>0&&c.timeout_ms<=600000,"invalid port/timeout");
    need(!c.host.empty()&&!c.database.empty()&&!c.user.empty(),"incomplete connection");
    for(const auto* s:{&c.host,&c.database,&c.user,&c.password}) need(s->find('\0')==std::string::npos,"NUL in connection");
}
} // namespace

ProvisionPlan buildProvisionPlan(const ProvisionConfig& c) {
    if (c.runtime.backend == SQLite) return buildSqlitePlan(c);
    ProvisionPlan p;
    try {
        need(ident(c.plugin_id,40),"unsafe plugin id (lowercase ASCII, at most 40)");
        validConnection(c.admin); validConnection(c.runtime);
        need(c.admin.backend==c.runtime.backend,"backend mismatch");
        need(c.admin.host==c.runtime.host&&c.admin.port==c.runtime.port&&c.admin.database==c.runtime.database,"admin/runtime source mismatch");
        need(c.admin.user!=c.runtime.user,"admin must differ from runtime identity");
        if(c.runtime.backend==PostgreSQL)
            need(c.runtime.user=="plugin_"+c.plugin_id,"PostgreSQL runtime user must be plugin_{id}");
        else need(ident(c.runtime.user),"unsafe runtime username");
        p.backend=c.runtime.backend; p.plugin_id=c.plugin_id; p.database=c.runtime.database;
        // The PG compiler validates its own bounded Unicode JSON; do not apply
        // the narrower ASCII-only non-PG parser to legacy PG metadata.
        if(p.backend!=PostgreSQL) {
            V declaredManifest=Reader(c.manifest_json).parse();
            if(const V* database=declaredManifest.find("database")) {
                const std::string& type=field(*database,"type",T::String).str;
                need(type==(p.backend==MySQL?"mysql":"mongodb"),"manifest database.type/backend mismatch");
            }
        }
        need(ident(p.database),"unsafe database name");
        if(p.backend!=PostgreSQL)need(p.database=="plugin_"+c.plugin_id,"non-PG backend requires independent plugin_{id} database");
        p.source_digest=digest(framed({std::to_string(p.backend),c.runtime.host,std::to_string(c.runtime.port),p.database,c.runtime.user}));
        p.schema_digest=digest(framed({c.schema_json,c.manifest_json}));
        const std::string scope="plugin_"+c.plugin_id, prefix=scope+"_";
        if(p.backend==PostgreSQL) {
            supervisor::SchemaPlan schema; std::string error;
            need(supervisor::compileSchema(c.schema_json,c.manifest_json,c.plugin_id,scope,schema,error),error);
            ProvisionStep s; s.kind="postgresql_schema"; s.name=scope;
            s.statements.push_back("CREATE SCHEMA "+qi(scope)+";");
            s.statements.push_back("REVOKE ALL ON SCHEMA "+qi(scope)+" FROM PUBLIC;");
            s.statements.push_back("GRANT USAGE ON SCHEMA "+qi(scope)+" TO "+qi(c.runtime.user)+";");
            s.statements.insert(s.statements.end(),schema.statements.begin(),schema.statements.end());
            p.steps.push_back(std::move(s));
        } else {
            need(p.backend==MySQL||p.backend==MongoDB,"unknown backend");
            V schema=Reader(c.schema_json).parse(), manifest=Reader(c.manifest_json).parse();
            need(manifest.isObject(),"manifest object required");
            need(field(manifest,"id",T::String).str==c.plugin_id,"manifest id mismatch");
            std::string version=field(schema,"version",T::String).str;
            need((version=="0"||version=="1")&&field(manifest,"schema_version",T::String).str==version,"schema version mismatch");
            need(field(schema,"backend",T::String).str==(p.backend==MySQL?"mysql":"mongodb"),"explicit backend required");
            if(const V* m=schema.find("migrations")) need(m->isArray()&&m->arr.empty(),"migrations require manual approval");
            for(const char* k:{"shared_tables","shared_tables_provide"}) if(const V* x=manifest.find(k)) need(x->isArray()&&x->arr.empty(),"shared tables forbidden");
            const auto& declared=field(manifest,"tables",T::Array).arr;
            const auto& objects=field(schema,p.backend==MySQL?"tables":"collections",T::Array).arr;
            const double count=field(field(manifest,"resources",T::Object),"table_count",T::Number).num;
            need(count==objects.size()&&count<=8&&declared.size()==objects.size(),"resource/table count mismatch");
            need((version=="0")==objects.empty(),"version/table count mismatch");
            std::set<std::string> expected,seen;
            for(const V& x:declared) need(x.isString()&&expected.insert(x.str).second,"duplicate manifest object");
            if(p.backend==MySQL) {
                fields(schema,{"backend","version","tables","migrations"});
                // Independent target only; no plugin-asserted arbitrary/shared database binding.
                need(p.database==scope,"MySQL requires dedicated database plugin_{id}");
                ProvisionStep db; db.kind="mysql_database"; db.name=p.database;
                db.statements.push_back("CREATE DATABASE "+mi(p.database)+" CHARACTER SET utf8mb4 COLLATE utf8mb4_bin"); p.steps.push_back(std::move(db));
            } else fields(schema,{"backend","version","collections","migrations"});
            size_t ordinal=0;
            for(const V& obj:objects) {
                std::string name=field(obj,"name",T::String).str;
                need(ident(name)&&name.size()>prefix.size()&&name.compare(0,prefix.size(),prefix)==0&&expected.count(name)&&seen.insert(name).second,"object prefix/manifest mismatch");
                ProvisionStep s; s.name=name;
                if(p.backend==MySQL) {
                    fields(obj,{"name","engine","columns","indexes"});
                    need(field(obj,"engine",T::String).str=="InnoDB","only InnoDB supported");
                    s.kind="mysql_table"; s.parent=p.database;
                    const auto& cols=field(obj,"columns",T::Array).arr; need(!cols.empty()&&cols.size()<=128,"invalid columns count");
                    std::set<std::string> cn; unsigned pk=0; std::string sql="CREATE TABLE "+mi(p.database)+"."+mi(name)+" (";
                    for(const V& col:cols) {
                        fields(col,{"name","type","primary_key","not_null","unique","default"});
                        std::string n=field(col,"name",T::String).str,t=field(col,"type",T::String).str;
                        need(ident(n)&&cn.insert(n).second&&mysqlType(t),"unsafe column/type");
                        bool primary=flag(col,"primary_key"); need(!primary||++pk<=1,"multiple primary keys");
                        if(cn.size()>1) sql+=", "; sql+=mi(n)+" "+t;
                        if(primary||flag(col,"not_null")) sql+=" NOT NULL";
                        if(const V* d=col.find("default")) sql+=" DEFAULT "+mysqlDefault(*d);
                        if(primary) sql+=" PRIMARY KEY"; if(flag(col,"unique")) sql+=" UNIQUE";
                    }
                    if(const V* indexes=obj.find("indexes")) {
                        need(indexes->isArray()&&indexes->arr.size()<=16,"invalid indexes"); size_t ix=0;
                        for(const V& index:indexes->arr) {
                            fields(index,{"columns","unique"}); const auto& columns=field(index,"columns",T::Array).arr;
                            need(!columns.empty()&&columns.size()<=16,"invalid index columns"); std::set<std::string> used;
                            sql+=flag(index,"unique")?", UNIQUE INDEX ":", INDEX ";
                            sql+=mi("pidx_"+std::to_string(ix++))+" (";
                            for(const V& x:columns) {need(x.isString()&&cn.count(x.str)&&used.insert(x.str).second,"unknown/duplicate index column"); if(used.size()>1)sql+=", "; sql+=mi(x.str);} sql+=")";
                        }
                    }
                    sql+=") ENGINE=InnoDB DEFAULT CHARACTER SET utf8mb4 COLLATE utf8mb4_bin"; s.statements.push_back(std::move(sql));
                } else {
                    fields(obj,{"name","validator","indexes"}); s.kind="mongo_collection";
                    V options=V::makeObject();
                    if(const V* v=obj.find("validator")) { fields(*v,{"$jsonSchema"}); validator(field(*v,"$jsonSchema",T::Object)); options.set("validator",*v); }
                    options.set("validationLevel",V::makeString("strict")); options.set("validationAction",V::makeString("error"));
                    V payload=V::makeObject(); payload.set("options",options); V indexes=V::makeArray();
                    if(const V* in=obj.find("indexes")) {
                        need(in->isArray()&&in->arr.size()<=16,"invalid indexes"); size_t ix=0;
                        for(const V& index:in->arr) {
                            fields(index,{"keys","unique"}); const V& keys=field(index,"keys",T::Object);
                            need(!keys.obj.empty()&&keys.obj.size()<=16,"invalid index keys");
                            for(const auto& kv:keys.obj) need(ident(kv.first)&&kv.second.isNumber()&&(kv.second.num==1||kv.second.num==-1),"only plain ascending/descending indexes allowed");
                            V item=V::makeObject(); item.set("key",keys); item.set("name",V::makeString("pidx_"+std::to_string(ix++))); item.set("unique",V::makeBool(flag(index,"unique"))); indexes.arr.push_back(std::move(item));
                        }
                    }
                    payload.set("indexes",indexes); s.options_json=ryjson::dump(payload);
                }
                p.steps.push_back(std::move(s)); ++ordinal;
            }
        }
        p.ok=true;
    } catch(const std::exception& e) { p.error=std::string("provision plan: ")+e.what(); p.steps.clear(); }
    return p;
}

ProvisionPlan buildProvisionPlan(Backend backend,const std::string& plugin_id,
                                const std::string& schema_json,const std::string& manifest_json,
                                const std::string& database) {
    ProvisionConfig c;
    c.plugin_id=plugin_id; c.schema_json=schema_json; c.manifest_json=manifest_json;
    c.admin.backend=c.runtime.backend=backend;
    if (backend == SQLite) {
        c.admin.database = c.runtime.database = database.empty() ? "/plan-only/" + plugin_id + ".db" : database;
        return buildSqlitePlan(c);
    }
    c.admin.host=c.runtime.host="plan-only.invalid";
    c.admin.port=c.runtime.port=backend==PostgreSQL?5432:backend==MySQL?3306:27017;
    c.admin.database=c.runtime.database=database.empty()?"plugin_"+plugin_id:database;
    c.admin.user="provision_plan_admin"; c.runtime.user="plugin_"+plugin_id;
    return buildProvisionPlan(c);
}

namespace {
struct Observation { bool exists=false; std::string fingerprint; };
class Executor {
public:
    virtual Observation inspect(const ProvisionStep&)=0;
    virtual void create(const ProvisionStep&)=0;
    virtual ~Executor()=default;
};
#ifdef HAVE_LIBPQ
using Pg=std::unique_ptr<PGresult,decltype(&PQclear)>;
class PgExecutor final:public Executor {
    std::unique_ptr<PGconn,decltype(&PQfinish)> db;
    const ProvisionConfig& c;
    Pg query(const std::string& sql,const std::vector<std::string>& values={}) {
        std::vector<const char*> args; for(const auto& v:values)args.push_back(v.c_str());
        Pg r(PQexecParams(db.get(),sql.c_str(),static_cast<int>(args.size()),nullptr,args.data(),nullptr,nullptr,0),PQclear);
        need(r&&(PQresultStatus(r.get())==PGRES_TUPLES_OK||PQresultStatus(r.get())==PGRES_COMMAND_OK),"PostgreSQL operation failed (no server text logged)"); return r;
    }
    std::string rows(const std::string& sql,const std::string& schema) {
        Pg r=query(sql,{schema}); std::vector<std::string> rows;
        for(int i=0;i<PQntuples(r.get());++i) { std::vector<std::string> cols;
            for(int j=0;j<PQnfields(r.get());++j) cols.push_back(PQgetisnull(r.get(),i,j)?"<NULL>":std::string(PQgetvalue(r.get(),i,j),PQgetlength(r.get(),i,j)));
            rows.push_back(framed(cols)); }
        std::sort(rows.begin(),rows.end()); return framed(rows);
    }
    void identity(PGconn* connection) {
        Pg r(PQexecParams(connection,"SELECT current_database(), current_user",0,nullptr,nullptr,nullptr,nullptr,0),PQclear);
        need(r&&PQresultStatus(r.get())==PGRES_TUPLES_OK&&PQntuples(r.get())==1&&
             c.runtime.database==PQgetvalue(r.get(),0,0),"PostgreSQL database identity mismatch");
    }
    static PGconn* open(const ConnectionConfig& x) {
        validTls(x);
        auto port=std::to_string(x.port),sec=std::to_string((x.timeout_ms+999)/1000);
        auto opts="-c search_path=pg_catalog -c statement_timeout="+std::to_string(x.timeout_ms)+" -c lock_timeout="+std::to_string(x.timeout_ms);
        const char* k[]={"host","port","dbname","user","password","connect_timeout","options","client_encoding",
                         "sslmode","sslrootcert","sslcert","sslkey",nullptr};
        const char* v[]={x.host.c_str(),port.c_str(),x.database.c_str(),x.user.c_str(),x.password.c_str(),sec.c_str(),opts.c_str(),"UTF8",
                         x.tls_required?"verify-full":"disable",x.tls_ca_file.c_str(),x.tls_cert_file.c_str(),x.tls_key_file.c_str(),nullptr};
        PGconn* raw=PQconnectdbParams(k,v,0);
        if(!raw||PQstatus(raw)!=CONNECTION_OK||(x.tls_required&&!PQsslInUse(raw))) {
            std::string detail=raw?PQerrorMessage(raw):"PQconnectdbParams returned null";
            while(!detail.empty()&&(detail.back()=='\n'||detail.back()=='\r'))detail.pop_back();
            std::string pw=x.password;
            unsigned char out[EVP_MAX_MD_SIZE]; unsigned int n=0;
            EVP_Digest(pw.data(),pw.size(),out,&n,EVP_sha256(),nullptr);
            std::string hexp; for(unsigned i=0;i<n&&i<8;++i){char b[3];snprintf(b,3,"%02x",out[i]);hexp+=b;}
            if(raw)PQfinish(raw); throw std::runtime_error("PostgreSQL connection failed ["+x.user+"@"+x.host+":"+std::to_string(x.port)+"/"+x.database+": pw_sha256_8="+hexp+" len="+std::to_string(pw.size())+": "+detail+"]"); } return raw;
    }
public:
    explicit PgExecutor(const ProvisionConfig& cfg):db(open(cfg.admin),PQfinish),c(cfg) {
        identity(db.get());
        Pg r=query("SELECT rolcanlogin AND NOT (rolsuper OR rolcreatedb OR rolcreaterole OR rolreplication OR rolbypassrls) AND NOT EXISTS (SELECT 1 FROM pg_catalog.pg_auth_members m WHERE m.member=r.oid) FROM pg_catalog.pg_roles r WHERE rolname=$1",{c.runtime.user});
        need(PQntuples(r.get())==1&&std::strcmp(PQgetvalue(r.get(),0,0),"t")==0,"runtime role missing/administrative/member; DBA must provision restricted LOGIN");
        // Authenticate the runtime credential and independently verify its identity.
        std::unique_ptr<PGconn,decltype(&PQfinish)> runtime(open(c.runtime),PQfinish); identity(runtime.get());
        Pg who(PQexecParams(runtime.get(),"SELECT current_user",0,nullptr,nullptr,nullptr,nullptr,0),PQclear);
        need(who&&PQresultStatus(who.get())==PGRES_TUPLES_OK&&PQntuples(who.get())==1&&c.runtime.user==PQgetvalue(who.get(),0,0),"runtime identity mismatch");
        Pg own=query("SELECT EXISTS (SELECT 1 FROM pg_catalog.pg_database WHERE datname=current_database() AND datdba=(SELECT oid FROM pg_catalog.pg_roles WHERE rolname=$1))",{c.runtime.user});
        need(std::strcmp(PQgetvalue(own.get(),0,0),"f")==0,"runtime must not own database");
    }
    Observation inspect(const ProvisionStep& s) override {
        Pg r=query("SELECT nspowner::text, nspacl::text FROM pg_catalog.pg_namespace WHERE nspname=$1",{s.name});
        Observation o; o.exists=PQntuples(r.get())!=0; if(!o.exists)return o;
        Pg owner=query("SELECT nspowner=(SELECT oid FROM pg_catalog.pg_roles WHERE rolname=$2), has_schema_privilege($2,nspname,'CREATE') FROM pg_catalog.pg_namespace WHERE nspname=$1",{s.name,c.runtime.user});
        need(PQntuples(owner.get())==1&&!std::strcmp(PQgetvalue(owner.get(),0,0),"f")&&!std::strcmp(PQgetvalue(owner.get(),0,1),"f"),"runtime owns schema/has CREATE");
        std::string snapshot;
        // Full catalog rows intentionally fail closed even for benign drift. Never
        // infer equivalence merely from names or CREATE IF NOT EXISTS.
        const char* queries[]={
            "SELECT row_to_json(n)::text FROM pg_catalog.pg_namespace n WHERE nspname=$1",
            "SELECT row_to_json(c)::text FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE n.nspname=$1",
            "SELECT row_to_json(a)::text FROM pg_catalog.pg_attribute a JOIN pg_catalog.pg_class c ON c.oid=a.attrelid JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE n.nspname=$1",
            "SELECT row_to_json(d)::text FROM pg_catalog.pg_attrdef d JOIN pg_catalog.pg_class c ON c.oid=d.adrelid JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE n.nspname=$1",
            "SELECT row_to_json(i)::text FROM pg_catalog.pg_index i JOIN pg_catalog.pg_class c ON c.oid=i.indrelid JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE n.nspname=$1",
            "SELECT row_to_json(k)::text FROM pg_catalog.pg_constraint k JOIN pg_catalog.pg_namespace n ON n.oid=k.connamespace WHERE n.nspname=$1",
            "SELECT row_to_json(p)::text FROM pg_catalog.pg_policy p JOIN pg_catalog.pg_class c ON c.oid=p.polrelid JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE n.nspname=$1",
            "SELECT row_to_json(t)::text FROM pg_catalog.pg_trigger t JOIN pg_catalog.pg_class c ON c.oid=t.tgrelid JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE n.nspname=$1",
            "SELECT row_to_json(s)::text FROM pg_catalog.pg_sequence s JOIN pg_catalog.pg_class c ON c.oid=s.seqrelid JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE n.nspname=$1"};
        for(const char* q:queries) snapshot+=rows(q,s.name);
        o.fingerprint=digest(snapshot); return o;
    }
    void create(const ProvisionStep& s) override {
        query("BEGIN");
        try {
            query("SET LOCAL search_path=pg_catalog");
            for(const auto& sql:s.statements) query(sql);
            query("COMMIT");
        } catch(...) { Pg r(PQexec(db.get(),"ROLLBACK"),PQclear); throw; }
    }
};
#endif
#ifdef HAVE_MARIADB
class MyExecutor final:public Executor {
    std::unique_ptr<MYSQL,decltype(&mysql_close)> db;
    const ProvisionConfig& c;
    void command(const std::string& s) { need(!mysql_real_query(db.get(),s.data(),static_cast<unsigned long>(s.size())),"MySQL operation failed (no server text logged)"); }
    std::vector<std::vector<std::string>> query(const std::string& s) {
        command(s); std::unique_ptr<MYSQL_RES,decltype(&mysql_free_result)> r(mysql_store_result(db.get()),mysql_free_result);
        need(bool(r),"MySQL metadata unavailable"); std::vector<std::vector<std::string>> out; MYSQL_ROW row;
        while((row=mysql_fetch_row(r.get()))) {auto sizes=mysql_fetch_lengths(r.get()); std::vector<std::string> cols;
            for(unsigned i=0;i<mysql_num_fields(r.get());++i) cols.push_back(row[i]?std::string(row[i],sizes[i]):"<NULL>"); out.push_back(std::move(cols));}
        need(!mysql_errno(db.get()),"MySQL metadata read failed"); return out;
    }
    static MYSQL* open(const ConnectionConfig& c) {
        validTls(c);
        MYSQL* d=mysql_init(nullptr); need(d,"MySQL initialization failed");
        unsigned sec=static_cast<unsigned>((c.timeout_ms+999)/1000),local=0; my_bool reconnect=0;
        const my_bool tls=c.tls_required?1:0;
        const unsigned protocol=MYSQL_PROTOCOL_TCP;
        // Connector/C options are enum values: do not guard these with #ifdef.
        if(mysql_options(d,MYSQL_OPT_SSL_ENFORCE,&tls)||
           mysql_options(d,MYSQL_OPT_SSL_VERIFY_SERVER_CERT,&tls)||
           (c.tls_required&&(mysql_options(d,MYSQL_OPT_PROTOCOL,&protocol)||
            mysql_ssl_set(d,c.tls_key_file.empty()?nullptr:c.tls_key_file.c_str(),
                          c.tls_cert_file.empty()?nullptr:c.tls_cert_file.c_str(),
                          c.tls_ca_file.c_str(),nullptr,nullptr)))) {
            mysql_close(d); throw std::runtime_error("MySQL TLS configuration failed"); }
        if(mysql_options(d,MYSQL_OPT_CONNECT_TIMEOUT,&sec)||mysql_options(d,MYSQL_OPT_READ_TIMEOUT,&sec)||mysql_options(d,MYSQL_OPT_WRITE_TIMEOUT,&sec)||
           mysql_options(d,MYSQL_OPT_LOCAL_INFILE,&local)||mysql_options(d,MYSQL_OPT_RECONNECT,&reconnect)||mysql_options(d,MYSQL_SET_CHARSET_NAME,"utf8mb4")||
           !mysql_real_connect(d,c.host.c_str(),c.user.c_str(),c.password.c_str(),nullptr,static_cast<unsigned>(c.port),nullptr,0)) {
            mysql_close(d); throw std::runtime_error("MySQL connection failed"); }
        if((mysql_get_ssl_cipher(d)!=nullptr)!=c.tls_required) {
            mysql_close(d); throw std::runtime_error("MySQL TLS negotiation mismatch"); } return d;
    }
public:
    explicit MyExecutor(const ProvisionConfig& cfg):db(open(cfg.admin),mysql_close),c(cfg) {
        command("SET SESSION sql_mode='STRICT_ALL_TABLES,NO_BACKSLASH_ESCAPES,NO_ENGINE_SUBSTITUTION'");
        // Runtime credentials/grants are pre-provisioned by the DBA. Native
        // authentication is checked without selecting the not-yet-created DB.
        std::unique_ptr<MYSQL,decltype(&mysql_close)> runtime(open(c.runtime),mysql_close);
        need(!mysql_real_query(runtime.get(),"SELECT CURRENT_USER()",21),"runtime identity unavailable");
        std::unique_ptr<MYSQL_RES,decltype(&mysql_free_result)> result(mysql_store_result(runtime.get()),mysql_free_result);
        MYSQL_ROW row=result?mysql_fetch_row(result.get()):nullptr;
        need(row&&row[0]&&std::string(row[0]).substr(0,c.runtime.user.size()+1)==c.runtime.user+"@","runtime identity mismatch");
        result.reset();
        // Account authorization is a DBA prerequisite, not inferred from username.
        need(!mysql_real_query(runtime.get(),"SHOW GRANTS",11),"runtime grants unavailable");
        result.reset(mysql_store_result(runtime.get())); need(bool(result),"runtime grants unavailable");
        bool scoped=false;
        while((row=mysql_fetch_row(result.get()))) {
            need(row[0],"invalid grants"); std::string grant=row[0];
            auto on=grant.find(" ON "),to=grant.find(" TO ");
            need(on!=std::string::npos&&to>on,"role/proxy grant requires DBA review");
            std::string privileges=grant.substr(0,on),target=grant.substr(on+4,to-on-4);
            if(privileges=="GRANT USAGE"&&target=="*.*") continue;
            std::string bound=c.runtime.database, escaped;
            // Database-level GRANT treats '_' and '%' as wildcards. Require
            // SHOW GRANTS to demonstrate an escaped, literal dedicated name.
            for(char ch:bound) {if(ch=='_')escaped+='\\'; escaped+=ch;}
            need(target==mi(escaped)+".*"&&grant.find("WITH GRANT OPTION")==std::string::npos,"runtime has wildcard/cross-database/grant privileges");
            need(privileges=="GRANT SELECT, INSERT, UPDATE, DELETE"||privileges=="GRANT SELECT, INSERT, UPDATE, DELETE, EXECUTE", "runtime privileges require restricted DML DBA grant");
            need(privileges.find("EXECUTE")==std::string::npos,"runtime EXECUTE forbidden"); scoped=true;
        }
        need(scoped,"runtime DML database grant missing");
    }
    Observation inspect(const ProvisionStep& s) override {
        Observation o;
        if(s.kind=="mysql_database") {
            auto rows=query("SELECT DEFAULT_CHARACTER_SET_NAME,DEFAULT_COLLATION_NAME FROM information_schema.SCHEMATA WHERE SCHEMA_NAME='"+s.name+"'");
            o.exists=!rows.empty(); if(o.exists) {need(rows.size()==1,"ambiguous database metadata"); o.fingerprint=digest(framed(rows[0]));} return o;
        }
        auto exists=query("SELECT TABLE_TYPE,ENGINE FROM information_schema.TABLES WHERE TABLE_SCHEMA='"+c.runtime.database+"' AND TABLE_NAME='"+s.name+"'");
        o.exists=!exists.empty(); if(!o.exists)return o;
        need(exists.size()==1&&exists[0].size()==2&&exists[0][0]=="BASE TABLE"&&exists[0][1]=="InnoDB","existing object is not InnoDB table");
        auto rows=query("SHOW CREATE TABLE "+mi(c.runtime.database)+"."+mi(s.name));
        need(rows.size()==1&&rows[0].size()==2,"table definition unavailable");
        auto triggers=query("SELECT TRIGGER_NAME FROM information_schema.TRIGGERS WHERE TRIGGER_SCHEMA='"+c.runtime.database+"' AND EVENT_OBJECT_TABLE='"+s.name+"'");
        need(triggers.empty(),"unexpected triggers require DBA review");
        o.fingerprint=digest(framed(rows[0])); return o;
    }
    void create(const ProvisionStep& s) override {for(const auto& sql:s.statements)command(sql);}
};
#endif
#if defined(HAVE_MONGOC) || defined(HAVE_LIBMONGOC)
using Bson=std::unique_ptr<bson_t,decltype(&bson_destroy)>;
class MongoExecutor final:public Executor {
    std::unique_ptr<mongoc_client_t,decltype(&mongoc_client_destroy)> client;
    std::unique_ptr<mongoc_database_t,decltype(&mongoc_database_destroy)> db;
    static mongoc_client_t* open(const ConnectionConfig& c) {
        validTls(c);
        static const bool initialized=[](){mongoc_init();return true;}(); (void)initialized;
        // Host is not interpolated into URI syntax (no option/credential injection).
        need(c.host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-")==std::string::npos,"Mongo host must be DNS/IPv4 literal");
        std::string raw="mongodb://"+c.host+":"+std::to_string(c.port)+"/";
        std::unique_ptr<mongoc_uri_t,decltype(&mongoc_uri_destroy)> uri(mongoc_uri_new(raw.c_str()),mongoc_uri_destroy); need(bool(uri),"Mongo URI failed");
        need(mongoc_uri_set_username(uri.get(),c.user.c_str())&&mongoc_uri_set_password(uri.get(),c.password.c_str())&&mongoc_uri_set_auth_source(uri.get(),c.database.c_str())&&
             mongoc_uri_set_option_as_int32(uri.get(),"connectTimeoutMS",c.timeout_ms)&&mongoc_uri_set_option_as_int32(uri.get(),"serverSelectionTimeoutMS",c.timeout_ms)&&mongoc_uri_set_option_as_int32(uri.get(),"socketTimeoutMS",c.timeout_ms)&&
             mongoc_uri_set_option_as_bool(uri.get(),"tls",c.tls_required)&&
             ( !c.tls_required||
               (mongoc_uri_set_option_as_bool(uri.get(),"tlsAllowInvalidCertificates",false)&&
                mongoc_uri_set_option_as_bool(uri.get(),"tlsAllowInvalidHostnames",false)&&
                mongoc_uri_set_option_as_utf8(uri.get(),"tlsCAFile",c.tls_ca_file.c_str())&&
                (c.tls_cert_file.empty()||mongoc_uri_set_option_as_utf8(uri.get(),"tlsCertificateKeyFile",c.tls_cert_file.c_str())))),"Mongo options failed");
        auto* cl=mongoc_client_new_from_uri(uri.get()); need(cl,"Mongo client failed"); return cl;
    }
    static Bson parse(const std::string& raw) {
        bson_error_t err{}; Bson b(bson_new_from_json(reinterpret_cast<const uint8_t*>(raw.data()),static_cast<ssize_t>(raw.size()),&err),bson_destroy); need(bool(b),"generated BSON invalid"); return b;
    }
    static std::string json(const bson_t* b) {
        size_t n=0; char* raw=bson_as_canonical_extended_json(b,&n); need(raw,"BSON serialization failed");
        std::string s(raw,n); bson_free(raw);
        // Preserve BSON document order: compound-index key order is semantic.
        // False-positive drift is preferable to treating reordered keys as equal.
        return s;
    }
    static std::vector<std::string> read(mongoc_cursor_t* raw) {
        std::unique_ptr<mongoc_cursor_t,decltype(&mongoc_cursor_destroy)> cursor(raw,mongoc_cursor_destroy); need(bool(cursor),"Mongo metadata unavailable");
        std::vector<std::string> out; const bson_t* b=nullptr; while(mongoc_cursor_next(cursor.get(),&b)) out.push_back(json(b));
        bson_error_t err{}; need(!mongoc_cursor_error(cursor.get(),&err),"Mongo metadata read failed"); std::sort(out.begin(),out.end()); return out;
    }
public:
    explicit MongoExecutor(const ProvisionConfig& c):client(open(c.admin),mongoc_client_destroy),db(mongoc_client_get_database(client.get(),c.runtime.database.c_str()),mongoc_database_destroy) {
        need(bool(db),"Mongo database unavailable");
        // Authenticate runtime without running plugin-supplied commands.
        std::unique_ptr<mongoc_client_t,decltype(&mongoc_client_destroy)> runtime(open(c.runtime),mongoc_client_destroy);
        bson_t ping=BSON_INITIALIZER; BSON_APPEND_INT32(&ping,"ping",1); bson_error_t err{};
        bool ok=mongoc_client_command_simple(runtime.get(),c.runtime.database.c_str(),&ping,nullptr,nullptr,&err); bson_destroy(&ping);
        need(ok,"Mongo runtime authentication failed");
        bson_t status=BSON_INITIALIZER,reply; BSON_APPEND_INT32(&status,"connectionStatus",1); BSON_APPEND_BOOL(&status,"showPrivileges",true);
        ok=mongoc_client_command_simple(runtime.get(),c.runtime.database.c_str(),&status,nullptr,&reply,&err); bson_destroy(&status);
        if(!ok) {bson_destroy(&reply); throw std::runtime_error("Mongo runtime authorization metadata unavailable");}
        V auth; std::string encoded=json(&reply); bson_destroy(&reply);
        need(ryjson::parse(encoded,auth),"Mongo authorization JSON invalid");
        const V& info=field(auth,"authInfo",T::Object);
        const auto& users=field(info,"authenticatedUsers",T::Array).arr;
        need(users.size()==1&&field(users[0],"user",T::String).str==c.runtime.user&&field(users[0],"db",T::String).str==c.runtime.database,"Mongo runtime identity mismatch");
        const auto& privileges=field(info,"authenticatedUserPrivileges",T::Array).arr;
        need(!privileges.empty(),"Mongo runtime privileges missing");
        static const std::set<std::string> allowed={"find","insert","update","remove","listCollections","listIndexes","killCursors"};
        const std::string prefix="plugin_"+c.plugin_id+"_";
        for(const V& privilege:privileges) {
            const V& resource=field(privilege,"resource",T::Object); fields(resource,{"db","collection"});
            need(field(resource,"db",T::String).str==c.runtime.database,"Mongo runtime cross-database/admin privilege");
            const std::string& collection=field(resource,"collection",T::String).str;
            need(collection.empty()||(ident(collection)&&collection.compare(0,prefix.size(),prefix)==0),"Mongo runtime unscoped collection privilege");
            for(const V& action:field(privilege,"actions",T::Array).arr)
                need(action.isString()&&allowed.count(action.str),"Mongo runtime management/executable privilege requires DBA review");
        }
    }
    Observation inspect(const ProvisionStep& s) override {
        V filter=V::makeObject(); V f=V::makeObject(); f.set("name",V::makeString(s.name)); filter.set("filter",f);
        auto opts=parse(ryjson::dump(filter)); auto collections=read(mongoc_database_find_collections_with_opts(db.get(),opts.get()));
        Observation o; o.exists=!collections.empty(); if(!o.exists)return o; need(collections.size()==1,"ambiguous collection metadata");
        std::unique_ptr<mongoc_collection_t,decltype(&mongoc_collection_destroy)> col(mongoc_database_get_collection(db.get(),s.name.c_str()),mongoc_collection_destroy);
        auto indexes=read(mongoc_collection_find_indexes_with_opts(col.get(),nullptr));
        o.fingerprint=digest(framed({framed(collections),framed(indexes)})); return o;
    }
    void create(const ProvisionStep& s) override {
        V payload; need(ryjson::parse(s.options_json,payload),"invalid internal Mongo plan");
        auto opts=parse(ryjson::dump(field(payload,"options",T::Object))); bson_error_t err{};
        std::unique_ptr<mongoc_collection_t,decltype(&mongoc_collection_destroy)> col(mongoc_database_create_collection(db.get(),s.name.c_str(),opts.get(),&err),mongoc_collection_destroy);
        need(bool(col),"Mongo create_collection failed");
        const auto& indexes=field(payload,"indexes",T::Array).arr;
        if(!indexes.empty()) {
            // Native index-model API; never accepts raw command/options from a package.
            std::vector<Bson> keys,options; std::vector<mongoc_index_model_t*> models;
            struct Cleanup {std::vector<mongoc_index_model_t*>& m; ~Cleanup(){for(auto* x:m)mongoc_index_model_destroy(x);}} cleanup{models};
            for(const V& index:indexes) {
                keys.push_back(parse(ryjson::dump(field(index,"key",T::Object)))); V o=V::makeObject();
                o.set("name",field(index,"name",T::String)); o.set("unique",V::makeBool(flag(index,"unique"))); options.push_back(parse(ryjson::dump(o)));
                auto* model=mongoc_index_model_new(keys.back().get(),options.back().get()); need(model,"Mongo index model failed"); models.push_back(model);
            }
            need(mongoc_collection_create_indexes_with_opts(col.get(),models.data(),models.size(),nullptr,nullptr,&err),"Mongo create_indexes failed; partial collection requires review");
        }
    }
};
#endif
std::unique_ptr<Executor> executor(const ProvisionConfig& c) {
    switch(c.runtime.backend) {
#ifdef HAVE_LIBPQ
        case PostgreSQL:return std::unique_ptr<Executor>(new PgExecutor(c));
#endif
#ifdef HAVE_MARIADB
        case MySQL:return std::unique_ptr<Executor>(new MyExecutor(c));
#endif
#if defined(HAVE_MONGOC) || defined(HAVE_LIBMONGOC)
        case MongoDB:return std::unique_ptr<Executor>(new MongoExecutor(c));
#endif
        default:throw std::runtime_error("native provisioning backend not built");
    }
}
#ifndef _WIN32
class Fd {
public:
    int n=-1; explicit Fd(int x=-1):n(x) {} ~Fd(){if(n>=0)::close(n);}
    Fd(const Fd&)=delete; Fd& operator=(const Fd&)=delete;
};
struct Journal {
    Fd fd;
    std::vector<std::string> fingerprints;
    bool pending=false;
    explicit Journal(const ProvisionConfig& c,const ProvisionPlan& p) {
        // Walk every path component without following symlinks. Reject relative
        // paths, traversal, a world/group accessible leaf, foreign ownership.
        need(!c.state_dir.empty()&&c.state_dir[0]=='/',"state_dir must be absolute host path");
        Fd directory(::open("/",O_RDONLY|O_DIRECTORY|O_CLOEXEC)); need(directory.n>=0,"state root unavailable");
        size_t at=1;
        while(at<c.state_dir.size()) {
            size_t end=c.state_dir.find('/',at); if(end==std::string::npos)end=c.state_dir.size();
            std::string part=c.state_dir.substr(at,end-at); at=end+1; if(part.empty())continue;
            need(part!="."&&part!="..","state path traversal forbidden");
            int next=::openat(directory.n,part.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
            need(next>=0,"state directory missing/symlink"); ::close(directory.n); directory.n=next;
        }
        struct stat st{}; need(!::fstat(directory.n,&st)&&st.st_uid==::geteuid()&&(st.st_mode&077)==0,"state directory must be host-owned mode 0700");
        std::string name=p.plugin_id+"_"+p.source_digest+".provision-journal";
        bool fresh=false;
        fd.n=::openat(directory.n,name.c_str(),O_RDWR|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
        if(fd.n>=0)fresh=true;
        else {need(errno==EEXIST,"journal create failed"); fd.n=::openat(directory.n,name.c_str(),O_RDWR|O_NOFOLLOW|O_CLOEXEC);}
        need(fd.n>=0&&!::fstat(fd.n,&st)&&S_ISREG(st.st_mode)&&st.st_nlink==1&&st.st_uid==::geteuid()&&(st.st_mode&0777)==0600,"journal must be host-owned regular 0600 file");
        need(!::flock(fd.n,LOCK_EX|LOCK_NB),"provision already in progress");
        if(fresh) { V h=V::makeObject(); h.set("format",V::makeString("plugindb-provision-1")); h.set("source",V::makeString(p.source_digest)); h.set("schema",V::makeString(p.schema_digest)); append(h); need(!::fsync(directory.n),"journal directory sync failed"); }
        need(!::fstat(fd.n,&st)&&st.st_size>0&&st.st_size<=1024*1024,"empty/oversized journal requires review");
        std::string raw(static_cast<size_t>(st.st_size),'\0'); size_t read=0;
        while(read<raw.size()) {ssize_t n=::pread(fd.n,&raw[read],raw.size()-read,static_cast<off_t>(read)); if(n<0&&errno==EINTR)continue; need(n>0,"journal read failed"); read+=static_cast<size_t>(n);}
        need(raw.back()=='\n',"torn journal requires review"); size_t start=0,number=0;
        while(start<raw.size()) {size_t end=raw.find('\n',start); V v=Reader(raw.substr(start,end-start)).parse(); start=end+1;
            if(number++==0) {
                fields(v,{"format","source","schema"});
                need(field(v,"format",T::String).str=="plugindb-provision-1"&&field(v,"source",T::String).str==p.source_digest&&field(v,"schema",T::String).str==p.schema_digest,"source/schema digest changed; manual migration required"); continue;
            }
            fields(v,{"step","phase","fingerprint"}); double index=field(v,"step",T::Number).num;
            need(index==fingerprints.size()&&index<p.steps.size(),"journal sequence invalid");
            std::string phase=field(v,"phase",T::String).str;
            if(phase=="pending") {need(!pending,"duplicate pending journal entry"); pending=true;}
            else {need(phase=="done"&&pending,"invalid journal phase"); auto hash=field(v,"fingerprint",T::String).str;
                need(hash.size()==64&&hash.find_first_not_of("0123456789abcdef")==std::string::npos,"invalid fingerprint"); fingerprints.push_back(hash); pending=false;}
        }
    }
    void append(const V& v) {
        std::string s=ryjson::dump(v)+"\n"; need(::lseek(fd.n,0,SEEK_END)>=0,"journal seek failed"); size_t at=0;
        while(at<s.size()) {ssize_t n=::write(fd.n,s.data()+at,s.size()-at); if(n<0&&errno==EINTR)continue; need(n>0,"journal write failed"); at+=static_cast<size_t>(n);}
        need(!::fsync(fd.n),"journal sync failed");
    }
    void record(size_t index,const char* phase,const std::string& hash="") {
        V v=V::makeObject(); v.set("step",V::makeNumber(static_cast<double>(index))); v.set("phase",V::makeString(phase));
        if(!hash.empty())v.set("fingerprint",V::makeString(hash)); append(v);
    }
};
#endif
} // namespace

ProvisionResult provision(const ProvisionConfig& c) {
    if (c.runtime.backend == SQLite) return provisionSqlite(c);
    ProvisionResult result; const ProvisionPlan p=buildProvisionPlan(c);
    if(!p.ok) {result.error=p.error; return result;}
#ifdef _WIN32
    result.needs_admin=true; result.error="secure POSIX journal unavailable on this platform; no database changes attempted";
#else
    try {
        Journal journal(c,p);
        auto exec=executor(c);
        // Inspect ALL completed steps before creating anything else. Journaling
        // alone is not evidence that live objects still have matching structure.
        for(size_t i=0;i<journal.fingerprints.size();++i) {
            Observation observed=exec->inspect(p.steps[i]);
            need(observed.exists&&observed.fingerprint==journal.fingerprints[i],"confirmed object missing or changed; manual migration required");
            ++result.completed_steps;
        }
        for(size_t i=journal.fingerprints.size();i<p.steps.size();++i) {
            Observation before=exec->inspect(p.steps[i]);
            need(!before.exists,"preexisting/unconfirmed object requires DBA review");
            // An interrupted step can be retried only if metadata proves the
            // object absent. An existing pending object is never adopted.
            if(!journal.pending)journal.record(i,"pending");
            exec->create(p.steps[i]);
            Observation after=exec->inspect(p.steps[i]); need(after.exists&&!after.fingerprint.empty(),"created object cannot be verified");
            journal.record(i,"done",after.fingerprint); journal.pending=false;
            ++result.completed_steps;
        }
        result.ok=true;
    } catch(const std::exception& e) {result.needs_admin=true; result.error=e.what();}
#endif
    return result;
}
} // namespace plugindb
