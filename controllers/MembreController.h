#pragma once
#include <drogon/HttpController.h>

using namespace drogon;

/**
 * MembreController
 * Gestion de l'équipe d'une entreprise (réservée à l'administrateur de l'entreprise).
 */
class MembreController : public HttpController<MembreController>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(MembreController::liste, "/api/v1/entreprises/{1}/equipe", Get, "AuthFilter");
    ADD_METHOD_TO(MembreController::ajouter, "/api/v1/entreprises/{1}/equipe", Post, "AuthFilter");
    ADD_METHOD_TO(MembreController::changerRole, "/api/v1/entreprises/{1}/equipe/{2}/role", Post, "AuthFilter");
    ADD_METHOD_TO(MembreController::changerStatut, "/api/v1/entreprises/{1}/equipe/{2}/statut", Post, "AuthFilter");
    METHOD_LIST_END

    void liste(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId);
    void ajouter(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId);
    void changerRole(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId, uint64_t membreId);
    void changerStatut(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId, uint64_t membreId);
};