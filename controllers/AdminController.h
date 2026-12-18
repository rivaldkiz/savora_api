#pragma once
#include <drogon/HttpController.h>

using namespace drogon;

/**
 * AdminController
 * Administration de la plateforme (réservée à l'administrateur général) :
 * tableau de bord, entreprises, plans, paiements, utilisateurs, journal d'audit.
 */
class AdminController : public HttpController<AdminController>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(AdminController::tableau, "/api/v1/admin/tableau-de-bord", Get, "AuthFilter", "AdminFilter");
    ADD_METHOD_TO(AdminController::entreprises, "/api/v1/admin/entreprises", Get, "AuthFilter", "AdminFilter");
    ADD_METHOD_TO(AdminController::statutEntreprise, "/api/v1/admin/entreprises/{1}/statut", Post, "AuthFilter", "AdminFilter");
    ADD_METHOD_TO(AdminController::plans, "/api/v1/admin/plans", Get, "AuthFilter", "AdminFilter");
    ADD_METHOD_TO(AdminController::creerPlan, "/api/v1/admin/plans", Post, "AuthFilter", "AdminFilter");
    ADD_METHOD_TO(AdminController::modifierPlan, "/api/v1/admin/plans/{1}", Post, "AuthFilter", "AdminFilter");
    ADD_METHOD_TO(AdminController::statutPlan, "/api/v1/admin/plans/{1}/statut", Post, "AuthFilter", "AdminFilter");
    ADD_METHOD_TO(AdminController::paiements, "/api/v1/admin/paiements", Get, "AuthFilter", "AdminFilter");
    ADD_METHOD_TO(AdminController::utilisateurs, "/api/v1/admin/utilisateurs", Get, "AuthFilter", "AdminFilter");
    ADD_METHOD_TO(AdminController::statutUtilisateur, "/api/v1/admin/utilisateurs/{1}/statut", Post, "AuthFilter", "AdminFilter");
    ADD_METHOD_TO(AdminController::journal, "/api/v1/admin/audit", Get, "AuthFilter", "AdminFilter");
    METHOD_LIST_END

    void tableau(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback);
    void entreprises(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback);
    void statutEntreprise(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t id);
    void plans(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback);
    void creerPlan(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback);
    void modifierPlan(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t id);
    void statutPlan(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t id);
    void paiements(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback);
    void utilisateurs(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback);
    void statutUtilisateur(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t id);
    void journal(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback);
};