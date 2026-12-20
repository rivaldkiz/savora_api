#include "AuthController.h"
#include <drogon/drogon.h>
#include <regex>
#include "../utils/Outils.h"

using namespace drogon;

// ------------------------------------------------------------
// Petites fonctions utilitaires (réservées à ce fichier)
// ------------------------------------------------------------

// Réponse d'erreur : { "message": "..." }
static HttpResponsePtr erreur(HttpStatusCode code, const std::string &message)
{
    Json::Value corps;
    corps["message"] = message;
    auto resp = HttpResponse::newHttpJsonResponse(corps);
    resp->setStatusCode(code);
    return resp;
}

// ------------------------------------------------------------
// Hachage des mots de passe : SHA-256 salé, répété 10 000 fois.
// Format stocké : "sel$hash" (le sel est généré aléatoirement)
// ------------------------------------------------------------
static const int NB_ITERATIONS = 10000;

// Calcule le hash d'un mot de passe avec un sel donné
static std::string calculerHash(const std::string &sel, const std::string &motDePasse)
{
    std::string h = utils::getSha256(sel + motDePasse);
    for (int i = 0; i < NB_ITERATIONS; ++i)
    {
        h = utils::getSha256(h + sel + motDePasse);
    }
    return h;
}

// Hache un mot de passe avec un nouveau sel aléatoire
static std::string hasherMotDePasse(const std::string &motDePasse)
{
    unsigned char octets[16];
    utils::secureRandomBytes(octets, sizeof(octets));
    std::string sel = utils::binaryStringToHex(octets, sizeof(octets));

    return sel + "$" + calculerHash(sel, motDePasse);
}

// Compare un mot de passe avec le hash stocké en base
static bool verifierMotDePasse(const std::string &stocke, const std::string &motDePasse)
{
    auto position = stocke.find('$');
    if (position == std::string::npos)
        return false;

    std::string sel = stocke.substr(0, position);
    std::string attendu = stocke.substr(position + 1);
    std::string calcule = calculerHash(sel, motDePasse);

    // Comparaison sur toute la longueur (pas d'arrêt au premier écart)
    if (attendu.size() != calcule.size())
        return false;
    unsigned char difference = 0;
    for (size_t i = 0; i < attendu.size(); ++i)
    {
        difference |= attendu[i] ^ calcule[i];
    }
    return difference == 0;
}

// Règles : 8 caractères minimum, une majuscule, un chiffre
static bool motDePasseValide(const std::string &mdp)
{
    bool majuscule = false;
    bool chiffre = false;
    for (char c : mdp)
    {
        if (c >= 'A' && c <= 'Z')
            majuscule = true;
        if (c >= '0' && c <= '9')
            chiffre = true;
    }
    return mdp.size() >= 8 && majuscule && chiffre;
}

// Charge l'utilisateur et ses entreprises, puis envoie la réponse JSON :
// { message, user: {...}, memberships: [ {id, entreprise_id, entreprise_nom, role} ] }
static void envoyerProfil(uint64_t userId,
                          HttpStatusCode code,
                          const std::string &message,
                          std::function<void(const HttpResponsePtr &)> callback)
{
    auto db = app().getDbClient();

    auto erreurBd = [callback](const orm::DrogonDbException &e)
    {
        LOG_ERROR << e.base().what();
        callback(erreur(k500InternalServerError, "Erreur serveur."));
    };

    db->execSqlAsync(
        "SELECT id, nom, email, telephone, photo, est_client FROM UTILISATEUR WHERE id = ?",
        [=](const orm::Result &users)
        {
            if (users.empty())
            {
                callback(erreur(k401Unauthorized, "Utilisateur introuvable."));
                return;
            }

            Json::Value utilisateur;
            utilisateur["id"] = (Json::UInt64)users[0]["id"].as<uint64_t>();
            utilisateur["nom"] = users[0]["nom"].as<std::string>();
            utilisateur["email"] = users[0]["email"].as<std::string>();
            utilisateur["telephone"] = users[0]["telephone"].as<std::string>();
            utilisateur["est_client"] = users[0]["est_client"].as<int>() != 0;
            utilisateur["photo"] = users[0]["photo"].isNull() ? Json::Value() : Json::Value(users[0]["photo"].as<std::string>());

            // Entreprises dont l'utilisateur est membre actif
            db->execSqlAsync(
                "SELECT m.id, m.entreprise_id, e.nom AS entreprise_nom, e.statut AS entreprise_statut, e.logo AS entreprise_logo, m.role "
                "FROM MEMBRE_ENTREPRISE m "
                "JOIN ENTREPRISE e ON e.id = m.entreprise_id "
                "WHERE m.utilisateur_id = ? AND m.statut = 'ACTIF'",
                [=](const orm::Result &membres)
                {
                    Json::Value liste(Json::arrayValue);
                    for (const auto &ligne : membres)
                    {
                        Json::Value m;
                        m["id"] = (Json::UInt64)ligne["id"].as<uint64_t>();
                        m["entreprise_id"] = (Json::UInt64)ligne["entreprise_id"].as<uint64_t>();
                        m["entreprise_nom"] = ligne["entreprise_nom"].as<std::string>();
                        m["entreprise_statut"] = ligne["entreprise_statut"].as<std::string>(); // <-- la ligne manquante
                        m["role"] = ligne["role"].as<std::string>();
                        m["entreprise_logo"] = ligne["entreprise_logo"].isNull() ? Json::Value() : Json::Value(ligne["entreprise_logo"].as<std::string>());
                        liste.append(m);
                    }

                    Json::Value corps;
                    corps["message"] = message;
                    corps["user"] = utilisateur;
                    corps["memberships"] = liste;

                    auto resp = HttpResponse::newHttpJsonResponse(corps);
                    resp->setStatusCode(code);
                    callback(resp);
                },
                erreurBd,
                userId);
        },
        erreurBd,
        userId);
}

// ------------------------------------------------------------
// POST /api/v1/auth/register
// Corps : { nom, email, telephone, password }
// ------------------------------------------------------------
void AuthController::inscription(const HttpRequestPtr &req,
                                 std::function<void(const HttpResponsePtr &)> &&callback)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    std::string nom = json->get("nom", "").asString();
    std::string email = json->get("email", "").asString();
    std::string telephone = json->get("telephone", "").asString();
    std::string motDePasse = json->get("password", "").asString();

    // Validation des champs
    Json::Value erreurs(Json::objectValue);
    if (nom.empty())
        erreurs["nom"] = "Le nom complet est obligatoire.";
    if (!std::regex_match(email, std::regex("^\\S+@\\S+\\.\\S+$")))
        erreurs["email"] = "Adresse e-mail invalide.";
    if (!std::regex_match(telephone, std::regex("^\\+237[0-9]{9}$")))
        erreurs["telephone"] = "Le numéro doit contenir 9 chiffres après +237.";
    if (!motDePasseValide(motDePasse))
        erreurs["password"] = "Le mot de passe ne respecte pas toutes les règles.";

    if (!erreurs.empty())
    {
        Json::Value corps;
        corps["message"] = "Veuillez corriger les champs en erreur.";
        corps["errors"] = erreurs;
        auto resp = HttpResponse::newHttpJsonResponse(corps);
        resp->setStatusCode(k422UnprocessableEntity);
        callback(resp);
        return;
    }

    auto db = app().getDbClient();
    auto erreurBd = [callback](const orm::DrogonDbException &e)
    {
        LOG_ERROR << e.base().what();
        callback(erreur(k500InternalServerError, "Erreur serveur."));
    };

    // 1) L'e-mail est-il déjà utilisé ?
    db->execSqlAsync(
        "SELECT id FROM UTILISATEUR WHERE email = ?",
        [=](const orm::Result &r)
        {
            if (!r.empty())
            {
                Json::Value corps;
                corps["message"] = "Cette adresse e-mail est déjà utilisée.";
                corps["errors"]["email"] = "Cette adresse e-mail est déjà utilisée.";
                auto resp = HttpResponse::newHttpJsonResponse(corps);
                resp->setStatusCode(k409Conflict);
                callback(resp);
                return;
            }

            // 2) Hachage puis insertion
            std::string hash = hasherMotDePasse(motDePasse);

            db->execSqlAsync(
                "INSERT INTO UTILISATEUR (nom, email, telephone, password) VALUES (?, ?, ?, ?)",
                [callback, email](const orm::Result &res)
                {
                    // Les achats enregistrés avant l'inscription (même e-mail) rejoignent le compte
                    Outils::rattacherAchats(res.insertId(), email);

                    Json::Value corps;
                    corps["message"] = "Compte créé avec succès.";
                    corps["id"] = (Json::UInt64)res.insertId();
                    auto resp = HttpResponse::newHttpJsonResponse(corps);
                    resp->setStatusCode(k201Created);
                    callback(resp);
                },
                erreurBd,
                nom, email, telephone, hash);
        },
        erreurBd,
        email);
}

// ------------------------------------------------------------
// POST /api/v1/auth/login
// Corps : { email, password }
// ------------------------------------------------------------
void AuthController::connexion(const HttpRequestPtr &req,
                               std::function<void(const HttpResponsePtr &)> &&callback)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    std::string email = json->get("email", "").asString();
    std::string motDePasse = json->get("password", "").asString();

    if (email.empty() || motDePasse.empty())
    {
        callback(erreur(k400BadRequest, "L'e-mail et le mot de passe sont obligatoires."));
        return;
    }

    auto db = app().getDbClient();

    db->execSqlAsync(
        "SELECT id, password, statut FROM UTILISATEUR WHERE email = ?",
        [req, callback, motDePasse](const orm::Result &r)
        {
            // Même message si l'e-mail n'existe pas ou si le mot de passe est faux
            if (r.empty() ||
                !verifierMotDePasse(r[0]["password"].as<std::string>(), motDePasse))
            {
                callback(erreur(k401Unauthorized, "E-mail ou mot de passe incorrect."));
                return;
            }

            if (r[0]["statut"].as<std::string>() != "ACTIF")
            {
                callback(erreur(k403Forbidden, "Ce compte est désactivé."));
                return;
            }

            // Connexion réussie : on mémorise l'utilisateur dans la session
            uint64_t userId = r[0]["id"].as<uint64_t>();
            req->session()->insert("user_id", userId);

            envoyerProfil(userId, k200OK, "Connexion réussie.", callback);
        },
        [callback](const orm::DrogonDbException &e)
        {
            LOG_ERROR << e.base().what();
            callback(erreur(k500InternalServerError, "Erreur serveur."));
        },
        email);
}

// ------------------------------------------------------------
// POST /api/v1/auth/logout
// ------------------------------------------------------------
void AuthController::deconnexion(const HttpRequestPtr &req,
                                 std::function<void(const HttpResponsePtr &)> &&callback)
{
    req->session()->clear();

    Json::Value corps;
    corps["message"] = "Déconnexion réussie.";
    callback(HttpResponse::newHttpJsonResponse(corps));
}

// ------------------------------------------------------------
// GET /api/v1/auth/me
// Retourne l'utilisateur connecté (utile pour React au chargement)
// ------------------------------------------------------------
void AuthController::moi(const HttpRequestPtr &req,
                         std::function<void(const HttpResponsePtr &)> &&callback)
{
    if (!req->session()->find("user_id"))
    {
        callback(erreur(k401Unauthorized, "Non connecté."));
        return;
    }

    uint64_t userId = req->session()->get<uint64_t>("user_id");
    envoyerProfil(userId, k200OK, "Utilisateur connecté.", callback);
}