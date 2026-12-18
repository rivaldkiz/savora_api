#pragma once
#include <drogon/HttpController.h>

using namespace drogon;

/**
 * ProduitController
 * Catalogue de produits d'une entreprise (réservé à l'administrateur de l'entreprise).
 */
class ProduitController : public HttpController<ProduitController>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(ProduitController::liste, "/api/v1/entreprises/{1}/produits", Get, "AuthFilter");
    ADD_METHOD_TO(ProduitController::creer, "/api/v1/entreprises/{1}/produits", Post, "AuthFilter");
    ADD_METHOD_TO(ProduitController::modifier, "/api/v1/entreprises/{1}/produits/{2}", Post, "AuthFilter");
    ADD_METHOD_TO(ProduitController::changerStatut, "/api/v1/entreprises/{1}/produits/{2}/statut", Post, "AuthFilter");
    METHOD_LIST_END

    void liste(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId);
    void creer(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId);
    void modifier(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId, uint64_t produitId);
    void changerStatut(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId, uint64_t produitId);
};