#pragma once
#include <drogon/HttpController.h>

using namespace drogon;

/**
 * BienController
 * Détail d'un bien du client : produit, garanties complètes, tickets liés.
 */
class BienController : public HttpController<BienController>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(BienController::detail, "/api/v1/client/biens/{1}", Get, "AuthFilter");
    METHOD_LIST_END

    void detail(const HttpRequestPtr &req,
                std::function<void(const HttpResponsePtr &)> &&callback,
                uint64_t id);
};