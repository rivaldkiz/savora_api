#include "AuthFilter.h"

void AuthFilter::doFilter(const HttpRequestPtr &req,
                          FilterCallback &&fcb,
                          FilterChainCallback &&fccb)
{
    // Utilisateur connecté : on laisse passer la requête
    if (req->session() && req->session()->find("user_id"))
    {
        fccb();
        return;
    }

    Json::Value corps;
    corps["message"] = "Non connecté.";
    auto resp = HttpResponse::newHttpJsonResponse(corps);
    resp->setStatusCode(k401Unauthorized);
    fcb(resp);
}