#pragma once
#include <drogon/HttpController.h>

using namespace drogon;

/**
 * ClientController
 * Données du dashboard client (toutes les routes exigent une connexion).
 */
class ClientController : public HttpController<ClientController>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(ClientController::stats, "/api/v1/client/stats", Get, "AuthFilter");
    ADD_METHOD_TO(ClientController::biens, "/api/v1/client/biens", Get, "AuthFilter");
    ADD_METHOD_TO(ClientController::notifications, "/api/v1/client/notifications", Get, "AuthFilter");
    ADD_METHOD_TO(ClientController::toutMarquerLu, "/api/v1/client/notifications/read-all", Post, "AuthFilter");
    ADD_METHOD_TO(ClientController::marquerLue, "/api/v1/client/notifications/{1}/read", Post, "AuthFilter");
    METHOD_LIST_END

    void stats(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback);
    void biens(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback);
    void notifications(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback);
    void toutMarquerLu(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback);
    void marquerLue(const HttpRequestPtr &req,
                    std::function<void(const HttpResponsePtr &)> &&callback,
                    uint64_t id);
};