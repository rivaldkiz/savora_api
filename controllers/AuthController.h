#pragma once
#include <drogon/HttpController.h>

using namespace drogon;

/**
 * AuthController
 * Authentification : inscription, connexion, déconnexion, profil connecté.
 * Les réponses sont en JSON. La connexion est gardée par une session (cookie).
 */
class AuthController : public HttpController<AuthController>
{
public:
  METHOD_LIST_BEGIN
  ADD_METHOD_TO(AuthController::inscription, "/api/v1/auth/register", Post);
  ADD_METHOD_TO(AuthController::connexion, "/api/v1/auth/login", Post);
  ADD_METHOD_TO(AuthController::deconnexion, "/api/v1/auth/logout", Post);
  ADD_METHOD_TO(AuthController::moi, "/api/v1/auth/me", Get);
  METHOD_LIST_END

  void inscription(const HttpRequestPtr &req,
                   std::function<void(const HttpResponsePtr &)> &&callback);

  void connexion(const HttpRequestPtr &req,
                 std::function<void(const HttpResponsePtr &)> &&callback);

  void deconnexion(const HttpRequestPtr &req,
                   std::function<void(const HttpResponsePtr &)> &&callback);

  void moi(const HttpRequestPtr &req,
           std::function<void(const HttpResponsePtr &)> &&callback);
};