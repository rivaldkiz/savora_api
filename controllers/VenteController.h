#pragma once
#include <drogon/HttpController.h>

using namespace drogon;

/**
 * VenteController
 * Ventes (acquisitions) d'une entreprise : enregistrement manuel, liste, détail.
 * Une vente génère un bien client par exemplaire vendu, avec sa garantie.
 * Réservé à l'administrateur de l'entreprise.
 */
class VenteController : public HttpController<VenteController>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(VenteController::liste, "/api/v1/entreprises/{1}/ventes", Get, "AuthFilter");
    ADD_METHOD_TO(VenteController::creer, "/api/v1/entreprises/{1}/ventes", Post, "AuthFilter");
    ADD_METHOD_TO(VenteController::detail, "/api/v1/entreprises/{1}/ventes/{2}", Get, "AuthFilter");
    METHOD_LIST_END

    void liste(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId);
    void creer(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId);
    void detail(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId, uint64_t acquisitionId);
};