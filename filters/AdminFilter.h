#pragma once
#include <drogon/HttpFilter.h>

using namespace drogon;

/**
 * AdminFilter
 * Réserve une route à l'administrateur général de la plateforme (rôle ADMIN_GENERAL).
 */
class AdminFilter : public HttpFilter<AdminFilter>
{
public:
    void doFilter(const HttpRequestPtr &req,
                  FilterCallback &&fcb,
                  FilterChainCallback &&fccb) override;
};