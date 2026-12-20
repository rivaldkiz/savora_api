#include "ProfilController.h"
#include "../utils/Outils.h"
#include "../utils/MotDePasse.h"
#include "../utils/Fichiers.h"
#include <algorithm>
#include <regex>

using namespace drogon;
using namespace Outils;

static std::string minuscules(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c)
                   { return std::tolower(c); });
    return s;
}

// Les mots de passe ne sont jamais « nettoyés » : on les lit tels quels
static std::string brut(const Json::Value &json, const char *cle)
{
    return json[cle].isString() ? json[cle].asString() : "";
}

// ------------------------------------------------------------
// POST /api/v1/profil
// Corps : { nom, email, telephone?, mot_de_passe_actuel? }  (le mot de passe est exigé si l'e-mail change)
// ------------------------------------------------------------
void ProfilController::modifier(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    uint64_t uid = idUtilisateur(req);
    std::string nom = texte(*json, "nom");
    std::string email = texte(*json, "email");
    std::string telephone = texte(*json, "telephone");
    std::string actuel = brut(*json, "mot_de_passe_actuel");

    Json::Value erreurs(Json::objectValue);
    if (nom.empty())
        erreurs["nom"] = "Le nom est obligatoire.";
    else if (nom.size() > 150)
        erreurs["nom"] = "Le nom est trop long.";
    if (email.empty() || email.size() > 180 || !std::regex_match(email, std::regex("^\\S+@\\S+\\.\\S+$")))
        erreurs["email"] = "Adresse e-mail invalide.";
    if (!telephone.empty() && !std::regex_match(telephone, std::regex("^\\+237[0-9]{9}$")))
        erreurs["telephone"] = "Le numéro doit contenir 9 chiffres après +237.";
    if (!erreurs.empty())
    {
        callback(erreurValidation(erreurs));
        return;
    }

    auto erreurBd = [callback](const orm::DrogonDbException &e)
    { erreurServeur(callback, e); };

    app().getDbClient()->execSqlAsync(
        "SELECT nom, email, telephone, password FROM UTILISATEUR WHERE id = ?",
        [=](const orm::Result &r)
        {
            if (r.empty())
            {
                callback(erreur(k404NotFound, "Compte introuvable."));
                return;
            }
            std::string ancienNom = r[0]["nom"].as<std::string>();
            std::string ancienEmail = r[0]["email"].as<std::string>();
            std::string ancienTel = r[0]["telephone"].isNull() ? "" : r[0]["telephone"].as<std::string>();
            std::string hash = r[0]["password"].as<std::string>();
            bool emailChange = minuscules(email) != minuscules(ancienEmail);

            if (emailChange && !MotDePasse::verifier(hash, actuel))
            {
                Json::Value e(Json::objectValue);
                e["mot_de_passe_actuel"] = "Mot de passe incorrect : il est demandé pour changer d'adresse e-mail.";
                callback(erreurValidation(e));
                return;
            }

            auto appliquer = [=]()
            {
                app().getDbClient()->execSqlAsync(
                    "UPDATE UTILISATEUR SET nom = ?, email = ?, telephone = NULLIF(?, '') WHERE id = ?",
                    [=](const orm::Result &)
                    {
                        Json::Value valeur;
                        valeur["nom_modifie"] = (nom != ancienNom);
                        valeur["telephone_modifie"] = (telephone != ancienTel);
                        valeur["email_modifie"] = emailChange;
                        if (emailChange)
                        {
                            valeur["ancien_email"] = ancienEmail;
                            valeur["nouvel_email"] = email;
                        }
                        audit(req, uid, 0, "PROFIL_MODIFIE", "UTILISATEUR", uid, valeur);

                        if (emailChange)
                            notifier(uid,
                                     "Adresse e-mail modifiée",
                                     "L'adresse de connexion de votre compte est maintenant " + email + ".",
                                     "SYSTEME");

                        Json::Value corps;
                        corps["message"] = "Profil mis à jour.";
                        callback(HttpResponse::newHttpJsonResponse(corps));
                    },
                    erreurBd,
                    nom, email, telephone, uid);
            };

            if (!emailChange)
            {
                appliquer();
                return;
            }

            // La nouvelle adresse ne doit appartenir à personne d'autre
            app().getDbClient()->execSqlAsync(
                "SELECT id FROM UTILISATEUR WHERE LOWER(email) = LOWER(?) AND id <> ?",
                [=](const orm::Result &rd)
                {
                    if (!rd.empty())
                    {
                        Json::Value e(Json::objectValue);
                        e["email"] = "Cette adresse e-mail est déjà utilisée.";
                        auto resp = erreurValidation(e);
                        resp->setStatusCode(k409Conflict);
                        callback(resp);
                        return;
                    }
                    appliquer();
                },
                erreurBd,
                email, uid);
        },
        erreurBd,
        uid);
}

// ------------------------------------------------------------
// POST /api/v1/profil/mot-de-passe
// Corps : { actuel, nouveau }
// ------------------------------------------------------------
void ProfilController::changerMotDePasse(const HttpRequestPtr &req,
                                         std::function<void(const HttpResponsePtr &)> &&callback)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    uint64_t uid = idUtilisateur(req);
    std::string actuel = brut(*json, "actuel");
    std::string nouveau = brut(*json, "nouveau");

    Json::Value erreurs(Json::objectValue);
    if (actuel.empty())
        erreurs["actuel"] = "Saisissez votre mot de passe actuel.";
    if (!MotDePasse::valide(nouveau))
        erreurs["nouveau"] = "Le nouveau mot de passe doit avoir 8 caractères, une majuscule et un chiffre.";
    else if (nouveau == actuel)
        erreurs["nouveau"] = "Le nouveau mot de passe doit être différent de l'actuel.";
    if (!erreurs.empty())
    {
        callback(erreurValidation(erreurs));
        return;
    }

    app().getDbClient()->execSqlAsync(
        "SELECT password FROM UTILISATEUR WHERE id = ?",
        [=](const orm::Result &r)
        {
            if (r.empty() || !MotDePasse::verifier(r[0]["password"].as<std::string>(), actuel))
            {
                Json::Value e(Json::objectValue);
                e["actuel"] = "Mot de passe actuel incorrect.";
                callback(erreurValidation(e));
                return;
            }

            app().getDbClient()->execSqlAsync(
                "UPDATE UTILISATEUR SET password = ? WHERE id = ?",
                [=](const orm::Result &)
                {
                    // Jamais le mot de passe dans le journal : seulement le fait qu'il a changé
                    audit(req, uid, 0, "MOT_DE_PASSE_CHANGE", "UTILISATEUR", uid, Json::Value(Json::objectValue));
                    notifier(uid,
                             "Mot de passe modifié",
                             "Le mot de passe de votre compte vient d'être modifié. Si ce n'est pas vous, contactez l'administration.",
                             "SYSTEME");

                    Json::Value corps;
                    corps["message"] = "Mot de passe modifié.";
                    callback(HttpResponse::newHttpJsonResponse(corps));
                },
                [callback](const orm::DrogonDbException &e)
                { erreurServeur(callback, e); },
                MotDePasse::hasher(nouveau), uid);
        },
        [callback](const orm::DrogonDbException &e)
        { erreurServeur(callback, e); },
        uid);
}

// ------------------------------------------------------------
// POST /api/v1/profil/photo   (multipart, champ « fichier »)
// ------------------------------------------------------------
void ProfilController::televerserPhoto(const HttpRequestPtr &req,
                                       std::function<void(const HttpResponsePtr &)> &&callback)
{
    uint64_t uid = idUtilisateur(req);
    std::string chemin, message;
    if (!Fichiers::enregistrerImage(req, "avatars", chemin, message))
    {
        Json::Value e(Json::objectValue);
        e["fichier"] = message;
        callback(erreurValidation(e));
        return;
    }

    // Si la base échoue, l'image qu'on vient d'écrire est retirée
    auto erreurBd = [callback, chemin](const orm::DrogonDbException &e)
    {
        Fichiers::supprimer(chemin);
        erreurServeur(callback, e);
    };

    app().getDbClient()->execSqlAsync(
        "SELECT photo FROM UTILISATEUR WHERE id = ?",
        [=](const orm::Result &r)
        {
            std::string ancienne = (r.empty() || r[0]["photo"].isNull()) ? "" : r[0]["photo"].as<std::string>();

            app().getDbClient()->execSqlAsync(
                "UPDATE UTILISATEUR SET photo = ? WHERE id = ?",
                [=](const orm::Result &)
                {
                    if (!ancienne.empty())
                        Fichiers::supprimer(ancienne);

                    Json::Value valeur;
                    valeur["photo"] = chemin;
                    audit(req, uid, 0, "PHOTO_PROFIL_MODIFIEE", "UTILISATEUR", uid, valeur);

                    Json::Value corps;
                    corps["message"] = "Photo de profil mise à jour.";
                    corps["photo"] = chemin;
                    callback(HttpResponse::newHttpJsonResponse(corps));
                },
                erreurBd,
                chemin, uid);
        },
        erreurBd,
        uid);
}

// ------------------------------------------------------------
// POST /api/v1/profil/photo/supprimer
// ------------------------------------------------------------
void ProfilController::supprimerPhoto(const HttpRequestPtr &req,
                                      std::function<void(const HttpResponsePtr &)> &&callback)
{
    uint64_t uid = idUtilisateur(req);
    auto erreurBd = [callback](const orm::DrogonDbException &e)
    { erreurServeur(callback, e); };

    app().getDbClient()->execSqlAsync(
        "SELECT photo FROM UTILISATEUR WHERE id = ?",
        [=](const orm::Result &r)
        {
            if (r.empty() || r[0]["photo"].isNull())
            {
                Json::Value corps;
                corps["message"] = "Aucune photo à supprimer.";
                callback(HttpResponse::newHttpJsonResponse(corps));
                return;
            }
            std::string ancienne = r[0]["photo"].as<std::string>();

            app().getDbClient()->execSqlAsync(
                "UPDATE UTILISATEUR SET photo = NULL WHERE id = ?",
                [=](const orm::Result &)
                {
                    Fichiers::supprimer(ancienne);
                    audit(req, uid, 0, "PHOTO_PROFIL_SUPPRIMEE", "UTILISATEUR", uid, Json::Value(Json::objectValue));

                    Json::Value corps;
                    corps["message"] = "Photo supprimée.";
                    callback(HttpResponse::newHttpJsonResponse(corps));
                },
                erreurBd,
                uid);
        },
        erreurBd,
        uid);
}