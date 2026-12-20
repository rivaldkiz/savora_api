#pragma once
#include <drogon/HttpController.h>

using namespace drogon;

/**
 * EntrepriseParametresController
 * Informations et logo de l'entreprise (réservés à son administrateur).
 */
class EntrepriseParametresController : public HttpController<EntrepriseParametresController>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(EntrepriseParametresController::details, "/api/v1/entreprises/{1}/informations", Get, "AuthFilter");
    ADD_METHOD_TO(EntrepriseParametresController::modifier, "/api/v1/entreprises/{1}/informations", Post, "AuthFilter");
    ADD_METHOD_TO(EntrepriseParametresController::televerserLogo, "/api/v1/entreprises/{1}/logo", Post, "AuthFilter");
    ADD_METHOD_TO(EntrepriseParametresController::supprimerLogo, "/api/v1/entreprises/{1}/logo/supprimer", Post, "AuthFilter");
    METHOD_LIST_END

    void details(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId);
    void modifier(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId);
    void televerserLogo(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId);
    void supprimerLogo(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId);
};