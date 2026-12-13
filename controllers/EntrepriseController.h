#pragma once
#include <drogon/HttpController.h>

using namespace drogon;

/**
 * EntrepriseController
 * Création d'une entreprise par un utilisateur connecté (il en devient administrateur).
 */
class EntrepriseController : public HttpController<EntrepriseController>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(EntrepriseController::creer, "/api/v1/entreprises", Post, "AuthFilter");
    METHOD_LIST_END

    void creer(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback);
};
