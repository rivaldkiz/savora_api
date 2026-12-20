#include "EntrepriseParametresController.h"
#include "../utils/Outils.h"
#include "../utils/Fichiers.h"
#include <regex>

using namespace drogon;
using namespace Outils;

static const std::vector<std::string> ROLES_ADMIN = {"ADMIN_ENTREPRISE"};

static Json::Value texteOuNull(const orm::Row &ligne, const char *colonne)
{
    if (ligne[colonne].isNull())
        return Json::Value();
    return Json::Value(ligne[colonne].as<std::string>());
}

// GET /api/v1/entreprises/{id}/informations
void EntrepriseParametresController::details(const HttpRequestPtr &req,
                                             std::function<void(const HttpResponsePtr &)> &&callback,
                                             uint64_t entrepriseId)
{
    avecMembre(req, entrepriseId, ROLES_ADMIN, callback, [=](const Membre &)
               { app().getDbClient()->execSqlAsync(
                     "SELECT nom, nom_commercial, email, telephone, adresse, ville, secteur_activite, logo "
                     "FROM ENTREPRISE WHERE id = ?",
                     [callback](const orm::Result &r)
                     {
                         if (r.empty())
                         {
                             callback(erreur(k404NotFound, "Entreprise introuvable."));
                             return;
                         }
                         const auto &l = r[0];
                         Json::Value e;
                         e["nom"] = l["nom"].as<std::string>();
                         for (const char *cle : {"nom_commercial", "email", "telephone", "adresse", "ville", "secteur_activite", "logo"})
                             e[cle] = texteOuNull(l, cle);
                         callback(HttpResponse::newHttpJsonResponse(e));
                     },
                     [callback](const orm::DrogonDbException &e)
                     { erreurServeur(callback, e); },
                     entrepriseId); });
}

// POST /api/v1/entreprises/{id}/informations
// Corps : { nom, nom_commercial?, secteur_activite?, email?, telephone?, ville?, adresse? }
void EntrepriseParametresController::modifier(const HttpRequestPtr &req,
                                              std::function<void(const HttpResponsePtr &)> &&callback,
                                              uint64_t entrepriseId)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    uint64_t uid = idUtilisateur(req);
    std::string nom = texte(*json, "nom"), nomCommercial = texte(*json, "nom_commercial");
    std::string secteur = texte(*json, "secteur_activite"), email = texte(*json, "email");
    std::string telephone = texte(*json, "telephone"), ville = texte(*json, "ville"), adresse = texte(*json, "adresse");

    Json::Value erreurs(Json::objectValue);
    if (nom.empty())
        erreurs["nom"] = "Le nom de l'entreprise est obligatoire.";
    else if (nom.size() > 150)
        erreurs["nom"] = "Le nom est trop long (150 caractères maximum).";
    if (nomCommercial.size() > 150)
        erreurs["nom_commercial"] = "Le nom commercial est trop long.";
    if (secteur.size() > 120)
        erreurs["secteur_activite"] = "Le secteur d'activité est trop long.";
    if (!email.empty() && (email.size() > 180 || !std::regex_match(email, std::regex("^\\S+@\\S+\\.\\S+$"))))
        erreurs["email"] = "Adresse e-mail invalide.";
    if (!telephone.empty() && !std::regex_match(telephone, std::regex("^\\+237[0-9]{9}$")))
        erreurs["telephone"] = "Le numéro doit contenir 9 chiffres après +237.";
    if (ville.size() > 100)
        erreurs["ville"] = "Le nom de la ville est trop long.";
    if (adresse.size() > 255)
        erreurs["adresse"] = "L'adresse est trop longue.";
    if (!erreurs.empty())
    {
        callback(erreurValidation(erreurs));
        return;
    }

    avecMembre(req, entrepriseId, ROLES_ADMIN, callback, [=](const Membre &)
               { app().getDbClient()->execSqlAsync(
                     "UPDATE ENTREPRISE SET nom = ?, nom_commercial = NULLIF(?, ''), email = NULLIF(?, ''), "
                     "telephone = NULLIF(?, ''), adresse = NULLIF(?, ''), ville = NULLIF(?, ''), secteur_activite = NULLIF(?, '') "
                     "WHERE id = ?",
                     [=](const orm::Result &)
                     {
                         Json::Value valeur;
                         valeur["nom"] = nom;
                         valeur["ville"] = ville;
                         valeur["secteur_activite"] = secteur;
                         audit(req, uid, entrepriseId, "ENTREPRISE_MODIFIEE", "ENTREPRISE", entrepriseId, valeur);

                         Json::Value corps;
                         corps["message"] = "Informations de l'entreprise mises à jour.";
                         callback(HttpResponse::newHttpJsonResponse(corps));
                     },
                     [callback](const orm::DrogonDbException &e)
                     { erreurServeur(callback, e); },
                     nom, nomCommercial, email, telephone, adresse, ville, secteur, entrepriseId); });
}

// POST /api/v1/entreprises/{id}/logo   (multipart, champ « fichier »)
void EntrepriseParametresController::televerserLogo(const HttpRequestPtr &req,
                                                    std::function<void(const HttpResponsePtr &)> &&callback,
                                                    uint64_t entrepriseId)
{
    uint64_t uid = idUtilisateur(req);

    avecMembre(req, entrepriseId, ROLES_ADMIN, callback, [=](const Membre &)
               {
        std::string chemin, message;
        if (!Fichiers::enregistrerImage(req, "logos", chemin, message))
        {
            Json::Value e(Json::objectValue);
            e["fichier"] = message;
            callback(erreurValidation(e));
            return;
        }

        auto erreurBd = [callback, chemin](const orm::DrogonDbException &e) {
            Fichiers::supprimer(chemin);
            erreurServeur(callback, e);
        };

        app().getDbClient()->execSqlAsync(
            "SELECT logo FROM ENTREPRISE WHERE id = ?",
            [=](const orm::Result &r) {
                std::string ancien = (r.empty() || r[0]["logo"].isNull()) ? "" : r[0]["logo"].as<std::string>();

                app().getDbClient()->execSqlAsync(
                    "UPDATE ENTREPRISE SET logo = ? WHERE id = ?",
                    [=](const orm::Result &) {
                        if (!ancien.empty())
                            Fichiers::supprimer(ancien);

                        Json::Value valeur;
                        valeur["logo"] = chemin;
                        audit(req, uid, entrepriseId, "LOGO_ENTREPRISE_MODIFIE", "ENTREPRISE", entrepriseId, valeur);

                        Json::Value corps;
                        corps["message"] = "Logo mis à jour.";
                        corps["logo"] = chemin;
                        callback(HttpResponse::newHttpJsonResponse(corps));
                    },
                    erreurBd,
                    chemin, entrepriseId);
            },
            erreurBd,
            entrepriseId); });
}

// POST /api/v1/entreprises/{id}/logo/supprimer
void EntrepriseParametresController::supprimerLogo(const HttpRequestPtr &req,
                                                   std::function<void(const HttpResponsePtr &)> &&callback,
                                                   uint64_t entrepriseId)
{
    uint64_t uid = idUtilisateur(req);

    avecMembre(req, entrepriseId, ROLES_ADMIN, callback, [=](const Membre &)
               {
        auto erreurBd = [callback](const orm::DrogonDbException &e) { erreurServeur(callback, e); };

        app().getDbClient()->execSqlAsync(
            "SELECT logo FROM ENTREPRISE WHERE id = ?",
            [=](const orm::Result &r) {
                if (r.empty() || r[0]["logo"].isNull())
                {
                    Json::Value corps;
                    corps["message"] = "Aucun logo à supprimer.";
                    callback(HttpResponse::newHttpJsonResponse(corps));
                    return;
                }
                std::string ancien = r[0]["logo"].as<std::string>();

                app().getDbClient()->execSqlAsync(
                    "UPDATE ENTREPRISE SET logo = NULL WHERE id = ?",
                    [=](const orm::Result &) {
                        Fichiers::supprimer(ancien);
                        audit(req, uid, entrepriseId, "LOGO_ENTREPRISE_SUPPRIME", "ENTREPRISE", entrepriseId,
                              Json::Value(Json::objectValue));

                        Json::Value corps;
                        corps["message"] = "Logo supprimé.";
                        callback(HttpResponse::newHttpJsonResponse(corps));
                    },
                    erreurBd,
                    entrepriseId);
            },
            erreurBd,
            entrepriseId); });
}