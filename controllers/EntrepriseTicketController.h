#pragma once
#include <drogon/HttpController.h>

using namespace drogon;

/**
 * EntrepriseTicketController
 * Traitement des tickets par l'équipe d'une entreprise (admin, agent SAV, technicien).
 * Chaque route vérifie que l'utilisateur est membre actif de l'entreprise de l'URL.
 */
class EntrepriseTicketController : public HttpController<EntrepriseTicketController>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(EntrepriseTicketController::membres, "/api/v1/entreprises/{1}/membres", Get, "AuthFilter");
    ADD_METHOD_TO(EntrepriseTicketController::liste, "/api/v1/entreprises/{1}/tickets", Get, "AuthFilter");
    ADD_METHOD_TO(EntrepriseTicketController::detail, "/api/v1/entreprises/{1}/tickets/{2}", Get, "AuthFilter");
    ADD_METHOD_TO(EntrepriseTicketController::affecter, "/api/v1/entreprises/{1}/tickets/{2}/affecter", Post, "AuthFilter");
    ADD_METHOD_TO(EntrepriseTicketController::changerStatut, "/api/v1/entreprises/{1}/tickets/{2}/statut", Post, "AuthFilter");
    ADD_METHOD_TO(EntrepriseTicketController::changerPriorite, "/api/v1/entreprises/{1}/tickets/{2}/priorite", Post, "AuthFilter");
    ADD_METHOD_TO(EntrepriseTicketController::commenter, "/api/v1/entreprises/{1}/tickets/{2}/commentaires", Post, "AuthFilter");
    ADD_METHOD_TO(EntrepriseTicketController::cloturer, "/api/v1/entreprises/{1}/tickets/{2}/cloturer", Post, "AuthFilter");
    ADD_METHOD_TO(EntrepriseTicketController::changerCategorie, "/api/v1/entreprises/{1}/tickets/{2}/categorie", Post, "AuthFilter");
    METHOD_LIST_END

    void membres(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId);
    void liste(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId);
    void detail(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId, uint64_t ticketId);
    void affecter(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId, uint64_t ticketId);
    void changerStatut(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId, uint64_t ticketId);
    void changerPriorite(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId, uint64_t ticketId);
    void commenter(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId, uint64_t ticketId);
    void cloturer(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId, uint64_t ticketId);
    void changerCategorie(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t entrepriseId, uint64_t ticketId);
};