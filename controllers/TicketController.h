#pragma once
#include <drogon/HttpController.h>

using namespace drogon;

/**
 * TicketController
 * Tickets du client connecté : liste, création, détail, commentaires, confirmation.
 */
class TicketController : public HttpController<TicketController>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(TicketController::liste, "/api/v1/client/tickets", Get, "AuthFilter");
    ADD_METHOD_TO(TicketController::creer, "/api/v1/client/tickets", Post, "AuthFilter");
    ADD_METHOD_TO(TicketController::detail, "/api/v1/client/tickets/{1}", Get, "AuthFilter");
    ADD_METHOD_TO(TicketController::commenter, "/api/v1/client/tickets/{1}/commentaires", Post, "AuthFilter");
    ADD_METHOD_TO(TicketController::confirmer, "/api/v1/client/tickets/{1}/confirmer", Post, "AuthFilter");
    ADD_METHOD_TO(TicketController::refuser, "/api/v1/client/tickets/{1}/refuser", Post, "AuthFilter");
    METHOD_LIST_END

    void liste(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback);
    void creer(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback);
    void detail(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t id);
    void commenter(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t id);
    void confirmer(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t id);
    void refuser(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback, uint64_t id);
};