#pragma once
#include <drogon/HttpFilter.h>

using namespace drogon;

/**
 * AuthFilter
 * Bloque les routes protégées si l'utilisateur n'est pas connecté (session).
 */
class AuthFilter : public HttpFilter<AuthFilter>
{
public:
    void doFilter(const HttpRequestPtr &req,
                  FilterCallback &&fcb,
                  FilterChainCallback &&fccb) override;
};