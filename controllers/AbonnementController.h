#pragma once
#include <drogon/HttpController.h>

using namespace drogon;

/**
 * AbonnementController
 * Abonnement d'une entreprise et paiement simulé (réservés à l'administrateur de l'entreprise).
 */
class AbonnementController : public HttpController<AbonnementController>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(AbonnementController::etat, "/api/v1/entreprises/{1}/abonnement", Get, "AuthFilter");
    ADD_METHOD_TO(AbonnementController::souscrire, "/api/v1/entreprises/{1}/abonnement/souscrire", Post, "AuthFilter");
    ADD_METHOD_TO(AbonnementController::payer, "/api/v1/entreprises/{1}/abonnement/{2}/payer", Post, "AuthFilter");
    ADD_METHOD_TO(AbonnementController::simulateur, "/api/v1/simulateur/paiement", Post, "AuthFilter");
    METHOD_LIST_END

    void etat(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId);
    void souscrire(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId);
    void payer(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId, uint64_t abonnementId);
    void simulateur(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback);
};