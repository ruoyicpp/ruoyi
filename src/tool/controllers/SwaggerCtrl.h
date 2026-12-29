#pragma once
#include <drogon/HttpController.h>
#include "../../common/AjaxResult.h"
#include "../../common/OpenApiSpec.h"

// Swagger UI 托管（CDN 加载 swagger-ui，本地提供 OpenAPI 描述）
class SwaggerCtrl : public drogon::HttpController<SwaggerCtrl> {
public:
    METHOD_LIST_BEGIN
        ADD_METHOD_TO(SwaggerCtrl::uiHtml,   "/swagger-ui/index.html", drogon::Get);
        ADD_METHOD_TO(SwaggerCtrl::uiHtml,   "/swagger-ui/",           drogon::Get);
        ADD_METHOD_TO(SwaggerCtrl::apiDocs,  "/v2/api-docs",           drogon::Get);
        ADD_METHOD_TO(SwaggerCtrl::apiDocs3, "/v3/api-docs",           drogon::Get);
    METHOD_LIST_END

    // 返回 Swagger UI HTML（从 CDN 加载 swagger-ui-dist）
    void uiHtml(const drogon::HttpRequestPtr&,
                std::function<void(const drogon::HttpResponsePtr&)>&& cb) {
        auto resp = drogon::HttpResponse::newHttpResponse();
        resp->setContentTypeCode(drogon::CT_TEXT_HTML);
        resp->setBody(R"html(<!DOCTYPE html>
<html lang="zh-CN">
<head>
  <meta charset="UTF-8">
  <meta name="viewport" content="width=device-width,initial-scale=1">
  <title>RuoYi-Cpp API 文档</title>
  <link rel="stylesheet" href="https://cdn.jsdelivr.net/npm/swagger-ui-dist@5/swagger-ui.css">
  <style>
    body { margin: 0; background: #fafafa; }
    .topbar { display: none !important; }
    #swagger-ui { max-width: 1460px; margin: 0 auto; padding: 10px 20px; }
  </style>
</head>
<body>
<div id="swagger-ui"></div>
<script src="https://cdn.jsdelivr.net/npm/swagger-ui-dist@5/swagger-ui-bundle.js"></script>
<script>
window.onload = function () {
  SwaggerUIBundle({
    url: "/prod-api/v3/api-docs",
    dom_id: '#swagger-ui',
    presets: [SwaggerUIBundle.presets.apis, SwaggerUIBundle.SwaggerUIStandalonePreset],
    layout: "BaseLayout",
    deepLinking: true,
    defaultModelsExpandDepth: 1,
    defaultModelExpandDepth: 1
  })
}
</script>
</body>
</html>)html");
        cb(resp);
    }

    // OpenAPI 2.0 描述（供老版 Swagger UI 使用，重定向到 v3）
    void apiDocs(const drogon::HttpRequestPtr&,
                 std::function<void(const drogon::HttpResponsePtr&)>&& cb) {
        auto resp = drogon::HttpResponse::newHttpResponse();
        resp->setStatusCode(drogon::k302Found);
        resp->addHeader("Location", "/prod-api/v3/api-docs");
        cb(resp);
    }

    // OpenAPI 3.0 描述（spec 维护在 common/OpenApiSpec.h）
    void apiDocs3(const drogon::HttpRequestPtr&,
                  std::function<void(const drogon::HttpResponsePtr&)>&& cb) {
        cb(drogon::HttpResponse::newHttpJsonResponse(OpenApiSpec::build()));
    }

};
