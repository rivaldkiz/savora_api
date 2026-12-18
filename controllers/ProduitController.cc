#include "ProduitController.h"
#include "../utils/Outils.h"

using namespace drogon;
using namespace Outils;

static const std::vector<std::string> ROLES_ADMIN = {"ADMIN_ENTREPRISE"};

// Texte de la colonne, ou null JSON si la valeur est NULL en base
static Json::Value texteOuNull(const orm::Row &ligne, const char *colonne)
{
    if (ligne[colonne].isNull())
        return Json::Value();
    return Json::Value(ligne[colonne].as<std::string>());
}

// Prix : absent ou vide = non renseigné (-1) ; sinon un nombre positif ou nul
static bool lirePrix(const Json::Value &json, double &prix)
{
    const Json::Value &v = json["prix"];
    prix = -1.0;
    if (v.isNull() || (v.isString() && v.asString().empty()))
        return true;
    if (!v.isNumeric())
        return false;
    prix = v.asDouble();
    return prix >= 0.0 && prix <= 999999999.0;
}

// Lit et valide les champs d'un produit ; retourne les erreurs par champ (vide si tout est bon)
static Json::Value lireProduit(const Json::Value &json,
                               std::string &reference,
                               std::string &nom,
                               std::string &marque,
                               std::string &modele,
                               std::string &description,
                               double &prix)
{
    reference = texte(json, "reference");
    nom = texte(json, "nom");
    marque = texte(json, "marque");
    modele = texte(json, "modele");
    description = texte(json, "description");

    Json::Value erreurs(Json::objectValue);
    if (reference.empty())
        erreurs["reference"] = "La référence est obligatoire.";
    else if (reference.size() > 100)
        erreurs["reference"] = "La référence est trop longue (100 caractères maximum).";
    if (nom.empty())
        erreurs["nom"] = "Le nom est obligatoire.";
    else if (nom.size() > 180)
        erreurs["nom"] = "Le nom est trop long (180 caractères maximum).";
    if (marque.size() > 100)
        erreurs["marque"] = "La marque est trop longue.";
    if (modele.size() > 100)
        erreurs["modele"] = "Le modèle est trop long.";
    if (description.size() > 5000)
        erreurs["description"] = "La description est trop longue.";
    if (!lirePrix(json, prix))
        erreurs["prix"] = "Le prix doit être un nombre positif ou nul.";
    return erreurs;
}

static HttpResponsePtr erreurReferenceExistante()
{
    Json::Value e(Json::objectValue);
    e["reference"] = "Cette référence existe déjà dans votre catalogue.";
    auto resp = erreurValidation(e);
    resp->setStatusCode(k409Conflict);
    return resp;
}

// ------------------------------------------------------------
// GET /api/v1/entreprises/{id}/produits
// ------------------------------------------------------------
void ProduitController::liste(const HttpRequestPtr &req,
                              std::function<void(const HttpResponsePtr &)> &&callback,
                              uint64_t entrepriseId)
{
    avecMembre(req, entrepriseId, ROLES_ADMIN, callback, [=](const Membre &)
               { app().getDbClient()->execSqlAsync(
                     "SELECT p.id, p.reference, p.nom, p.marque, p.modele, p.description, p.prix, p.statut, "
                     "       (SELECT COALESCE(SUM(al.quantite), 0) FROM ACQUISITION_LIGNE al WHERE al.produit_id = p.id) AS vendus "
                     "FROM PRODUIT p WHERE p.entreprise_id = ? ORDER BY (p.statut = 'ACTIF') DESC, p.nom",
                     [callback](const orm::Result &r)
                     {
                         Json::Value liste(Json::arrayValue);
                         for (const auto &l : r)
                         {
                             Json::Value p;
                             p["id"] = (Json::UInt64)l["id"].as<uint64_t>();
                             p["reference"] = l["reference"].as<std::string>();
                             p["nom"] = l["nom"].as<std::string>();
                             p["marque"] = texteOuNull(l, "marque");
                             p["modele"] = texteOuNull(l, "modele");
                             p["description"] = texteOuNull(l, "description");
                             p["prix"] = l["prix"].isNull() ? Json::Value() : Json::Value(l["prix"].as<double>());
                             p["statut"] = l["statut"].as<std::string>();
                             p["vendus"] = (Json::Int64)l["vendus"].as<int64_t>();
                             liste.append(p);
                         }
                         Json::Value corps;
                         corps["produits"] = liste;
                         callback(HttpResponse::newHttpJsonResponse(corps));
                     },
                     [callback](const orm::DrogonDbException &e)
                     { erreurServeur(callback, e); },
                     entrepriseId); });
}

// ------------------------------------------------------------
// POST /api/v1/entreprises/{id}/produits
// Corps : { reference, nom, marque?, modele?, description?, prix? }
// ------------------------------------------------------------
void ProduitController::creer(const HttpRequestPtr &req,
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
    std::string reference, nom, marque, modele, description;
    double prix;
    Json::Value erreurs = lireProduit(*json, reference, nom, marque, modele, description, prix);
    if (!erreurs.empty())
    {
        callback(erreurValidation(erreurs));
        return;
    }

    avecMembre(req, entrepriseId, ROLES_ADMIN, callback, [=](const Membre &)
               {
        auto erreurBd = [callback](const orm::DrogonDbException &e) { erreurServeur(callback, e); };

        app().getDbClient()->execSqlAsync(
            "SELECT id FROM PRODUIT WHERE entreprise_id = ? AND reference = ?",
            [=](const orm::Result &r) {
                if (!r.empty())
                {
                    callback(erreurReferenceExistante());
                    return;
                }

                app().getDbClient()->execSqlAsync(
                    "INSERT INTO PRODUIT (entreprise_id, reference, nom, marque, modele, description, prix) "
                    "VALUES (?, ?, ?, NULLIF(?, ''), NULLIF(?, ''), NULLIF(?, ''), NULLIF(?, -1))",
                    [=](const orm::Result &ri) {
                        uint64_t produitId = ri.insertId();

                        Json::Value valeur;
                        valeur["reference"] = reference;
                        valeur["nom"] = nom;
                        valeur["prix"] = prix >= 0 ? Json::Value(prix) : Json::Value();
                        audit(req, uid, entrepriseId, "PRODUIT_CREE", "PRODUIT", produitId, valeur);

                        Json::Value corps;
                        corps["message"] = "Produit ajouté au catalogue.";
                        corps["id"] = (Json::UInt64)produitId;
                        auto resp = HttpResponse::newHttpJsonResponse(corps);
                        resp->setStatusCode(k201Created);
                        callback(resp);
                    },
                    erreurBd,
                    entrepriseId, reference, nom, marque, modele, description, prix);
            },
            erreurBd,
            entrepriseId, reference); });
}

// ------------------------------------------------------------
// POST /api/v1/entreprises/{id}/produits/{produitId}
// Mêmes champs que la création
// ------------------------------------------------------------
void ProduitController::modifier(const HttpRequestPtr &req,
                                 std::function<void(const HttpResponsePtr &)> &&callback,
                                 uint64_t entrepriseId,
                                 uint64_t produitId)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    uint64_t uid = idUtilisateur(req);
    std::string reference, nom, marque, modele, description;
    double prix;
    Json::Value erreurs = lireProduit(*json, reference, nom, marque, modele, description, prix);
    if (!erreurs.empty())
    {
        callback(erreurValidation(erreurs));
        return;
    }

    avecMembre(req, entrepriseId, ROLES_ADMIN, callback, [=](const Membre &)
               {
        auto erreurBd = [callback](const orm::DrogonDbException &e) { erreurServeur(callback, e); };

        // Le produit existe-t-il, et la référence est-elle libre (hors lui-même) ?
        app().getDbClient()->execSqlAsync(
            "SELECT (SELECT COUNT(*) FROM PRODUIT WHERE id = ? AND entreprise_id = ?) AS existe, "
            "       (SELECT COUNT(*) FROM PRODUIT WHERE entreprise_id = ? AND reference = ? AND id <> ?) AS doublon",
            [=](const orm::Result &r) {
                if (r[0]["existe"].as<int>() == 0)
                {
                    callback(erreur(k404NotFound, "Produit introuvable."));
                    return;
                }
                if (r[0]["doublon"].as<int>() > 0)
                {
                    callback(erreurReferenceExistante());
                    return;
                }

                app().getDbClient()->execSqlAsync(
                    "UPDATE PRODUIT SET reference = ?, nom = ?, marque = NULLIF(?, ''), modele = NULLIF(?, ''), "
                    "description = NULLIF(?, ''), prix = NULLIF(?, -1) WHERE id = ? AND entreprise_id = ?",
                    [=](const orm::Result &) {
                        Json::Value valeur;
                        valeur["reference"] = reference;
                        valeur["nom"] = nom;
                        valeur["prix"] = prix >= 0 ? Json::Value(prix) : Json::Value();
                        audit(req, uid, entrepriseId, "PRODUIT_MODIFIE", "PRODUIT", produitId, valeur);

                        Json::Value corps;
                        corps["message"] = "Produit mis à jour.";
                        callback(HttpResponse::newHttpJsonResponse(corps));
                    },
                    erreurBd,
                    reference, nom, marque, modele, description, prix, produitId, entrepriseId);
            },
            erreurBd,
            produitId, entrepriseId, entrepriseId, reference, produitId); });
}

// ------------------------------------------------------------
// POST /api/v1/entreprises/{id}/produits/{produitId}/statut
// Corps : { statut }  (ACTIF ou INACTIF)
// ------------------------------------------------------------
void ProduitController::changerStatut(const HttpRequestPtr &req,
                                      std::function<void(const HttpResponsePtr &)> &&callback,
                                      uint64_t entrepriseId,
                                      uint64_t produitId)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    uint64_t uid = idUtilisateur(req);
    std::string statut = texte(*json, "statut");
    if (statut != "ACTIF" && statut != "INACTIF")
    {
        Json::Value e(Json::objectValue);
        e["statut"] = "Statut invalide.";
        callback(erreurValidation(e));
        return;
    }

    avecMembre(req, entrepriseId, ROLES_ADMIN, callback, [=](const Membre &)
               {
        auto erreurBd = [callback](const orm::DrogonDbException &e) { erreurServeur(callback, e); };

        app().getDbClient()->execSqlAsync(
            "SELECT reference, statut FROM PRODUIT WHERE id = ? AND entreprise_id = ?",
            [=](const orm::Result &r) {
                if (r.empty())
                {
                    callback(erreur(k404NotFound, "Produit introuvable."));
                    return;
                }
                std::string reference = r[0]["reference"].as<std::string>();
                if (r[0]["statut"].as<std::string>() == statut)
                {
                    Json::Value corps;
                    corps["message"] = "Le produit a déjà ce statut.";
                    callback(HttpResponse::newHttpJsonResponse(corps));
                    return;
                }

                app().getDbClient()->execSqlAsync(
                    "UPDATE PRODUIT SET statut = ? WHERE id = ? AND entreprise_id = ?",
                    [=](const orm::Result &) {
                        Json::Value valeur;
                        valeur["reference"] = reference;
                        valeur["statut"] = statut;
                        audit(req, uid, entrepriseId, statut == "ACTIF" ? "PRODUIT_REACTIVE" : "PRODUIT_DESACTIVE",
                              "PRODUIT", produitId, valeur);

                        Json::Value corps;
                        corps["message"] = statut == "ACTIF" ? "Produit réactivé." : "Produit désactivé.";
                        callback(HttpResponse::newHttpJsonResponse(corps));
                    },
                    erreurBd,
                    statut, produitId, entrepriseId);
            },
            erreurBd,
            produitId, entrepriseId); });
}