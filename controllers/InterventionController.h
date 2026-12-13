#pragma once
#include <drogon/HttpController.h>

using namespace drogon;

/**
 * InterventionController
 * Interventions techniques liées aux tickets d'une entreprise.
 * Chaque route vérifie que l'utilisateur est membre actif de l'entreprise de l'URL.
 */
class InterventionController : public HttpController<InterventionController>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(InterventionController::liste, "/api/v1/entreprises/{1}/interventions", Get, "AuthFilter");
    ADD_METHOD_TO(InterventionController::detail, "/api/v1/entreprises/{1}/interventions/{2}", Get, "AuthFilter");
    ADD_METHOD_TO(InterventionController::planifier, "/api/v1/entreprises/{1}/tickets/{2}/interventions", Post, "AuthFilter");
    ADD_METHOD_TO(InterventionController::modifier, "/api/v1/entreprises/{1}/interventions/{2}/modifier", Post, "AuthFilter");
    ADD_METHOD_TO(InterventionController::changerStatut, "/api/v1/entreprises/{1}/interventions/{2}/statut", Post, "AuthFilter");
    METHOD_LIST_END

    void liste(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId);
    void detail(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId, uint64_t interventionId);
    void planifier(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId, uint64_t ticketId);
    void modifier(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId, uint64_t interventionId);
    void changerStatut(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId, uint64_t interventionId);
};