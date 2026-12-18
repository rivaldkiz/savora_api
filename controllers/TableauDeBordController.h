#pragma once
#include <drogon/HttpController.h>

using namespace drogon;

/**
 * TableauDeBordController
 * Tableau de bord de l'espace entreprise, adapté au rôle du membre connecté.
 */
class TableauDeBordController : public HttpController<TableauDeBordController>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(TableauDeBordController::tableau, "/api/v1/entreprises/{1}/tableau-de-bord", Get, "AuthFilter");
    ADD_METHOD_TO(TableauDeBordController::sav, "/api/v1/entreprises/{1}/tableau-de-bord/sav", Get, "AuthFilter");
    ADD_METHOD_TO(TableauDeBordController::technicien, "/api/v1/entreprises/{1}/tableau-de-bord/technicien", Get, "AuthFilter");
    METHOD_LIST_END

    void tableau(const HttpRequestPtr &req,
                 std::function<void(const HttpResponsePtr &)> &&callback,
                 uint64_t entrepriseId);
    void sav(const HttpRequestPtr &req,
             std::function<void(const HttpResponsePtr &)> &&callback,
             uint64_t entrepriseId);
    void technicien(const HttpRequestPtr &req,
                    std::function<void(const HttpResponsePtr &)> &&callback,
                    uint64_t entrepriseId);
};