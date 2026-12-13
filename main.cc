
#include <drogon/drogon.h>
#include <set>
#include <string_view>
#include "utils/Taches.h"

int main()
{
    const std::set<std::string_view> allowedHeaders = {
        "Content-Type",
        "Authorization"};

    const auto originValidator = [](std::string_view origin)
    {
        return origin == "http://localhost:5173";
    };

    auto &app = drogon::app();

    // Gestion des requêtes CORS préliminaires OPTIONS
    app.registerPreRoutingAdvice(
        [allowedHeaders, originValidator](
            const drogon::HttpRequestPtr &req,
            drogon::AdviceCallback &&stop,
            drogon::AdviceChainCallback &&pass)
        {
            if (req->path().rfind("/api", 0) != 0 ||
                req->method() != drogon::Options)
            {
                pass();
                return;
            }

            auto response = drogon::HttpResponse::newOptionsResponse(
                req,
                allowedHeaders,
                originValidator,
                false,
                false,
                true,
                86400);

            if (response)
                stop(response);
            else
                pass();
        });

    // Ajout des en-têtes CORS aux réponses normales
    app.registerPostHandlingAdvice(
        [originValidator](
            const drogon::HttpRequestPtr &req,
            const drogon::HttpResponsePtr &resp)
        {
            if (req->path().rfind("/api", 0) == 0 &&
                originValidator(req->getHeader("origin")))
            {
                resp->addCorsHeaders(req);
            }
        });
    // Tâches quotidiennes (abonnements, garanties)
    app.registerBeginningAdvice([]()
                                { Taches::demarrer(); });

    app.loadConfigFile("config.json");
    app.run();

    return 0;
}
