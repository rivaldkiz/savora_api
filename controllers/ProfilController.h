#pragma once
#include <drogon/HttpController.h>

using namespace drogon;

/**
 * ProfilController
 * Profil de l'utilisateur connecté : informations, mot de passe, photo.
 */
class ProfilController : public HttpController<ProfilController>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(ProfilController::modifier, "/api/v1/profil", Post, "AuthFilter");
    ADD_METHOD_TO(ProfilController::changerMotDePasse, "/api/v1/profil/mot-de-passe", Post, "AuthFilter");
    ADD_METHOD_TO(ProfilController::televerserPhoto, "/api/v1/profil/photo", Post, "AuthFilter");
    ADD_METHOD_TO(ProfilController::supprimerPhoto, "/api/v1/profil/photo/supprimer", Post, "AuthFilter");
    METHOD_LIST_END

    void modifier(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback);
    void changerMotDePasse(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback);
    void televerserPhoto(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback);
    void supprimerPhoto(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback);
};