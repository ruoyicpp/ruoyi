#ifndef RUOYI_PLUGIN_DOCUMENT_SDK_H
#define RUOYI_PLUGIN_DOCUMENT_SDK_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Optional extension; base ServiceTable layout and seven OPS are unchanged.
 * Export int plugin_bind_document_services(const RyDocumentServices*) to opt in.
 * Copy the table during bind. Host invokes bind BEFORE plugin_load/start.
 * The host authenticates plugin identity and fixes source/database; plugins only
 * supply an authorized collection and structured operation body, never a URI.
 */
#define RUOYI_DOCUMENT_SDK_VERSION 1u
typedef struct RyDocumentServices {
    uint32_t version;
    uint32_t struct_size;
    /* op = find/insert/update/delete; JSON output owned by sdk_free.
     * return 0 success, -1 failure; error JSON contains code/message.
     * Never retry uncertain writes automatically. No transactions/commands/JS.
     */
    int (*document_operation)(const char* op, const char* collection,
                              const char* request_json, char** response_json);
    void (*sdk_free)(void*);
} RyDocumentServices;
typedef int (*ry_bind_document_services_fn)(const RyDocumentServices*);
#ifdef __cplusplus
}
#endif
#endif
