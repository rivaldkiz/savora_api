#include "AdminFilter.h"
#include <drogon/drogon.h>

static void refuserAdmin(const FilterCallback &fcb, HttpStatusCode code, const std::string &message)
{
    Json::Value corps;
    corps["message"] = message;
    auto resp = HttpResponse::newHttpJsonResponse(corps);
    resp->setStatusCode(code);
    fcb(resp);
}

void AdminFilter::doFilter(const HttpRequestPtr &req, FilterCallback &&fcb, FilterChainCallback &&fccb)
{
    if (!req->session() || !req->session()->find("user_id"))
    {
        refuserAdmin(fcb, k401Unauthorized, "Non connecté.");
        return;
    }
    uint64_t uid = req->session()->get<uint64_t>("user_id");

    auto suite = std::make_shared<std::pair<FilterCallback, FilterChainCallback>>(std::move(fcb), std::move(fccb));
    app().getDbClient()->execSqlAsync(
        "SELECT id FROM MEMBRE_ENTREPRISE WHERE utilisateur_id = ? AND role = 'ADMIN_GENERAL' AND statut = 'ACTIF' LIMIT 1",
        [suite](const orm::Result &r)
        {
            if (r.empty())
            {
                refuserAdmin(suite->first, k403Forbidden, "Accès réservé à l'administrateur général.");
                return;
            }
            suite->second();
        },
        [suite](const orm::DrogonDbException &e)
        {
            LOG_ERROR << e.base().what();
            refuserAdmin(suite->first, k500InternalServerError, "Erreur serveur.");
        },
        uid);
}