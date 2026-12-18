#include "InterventionController.h"
#include "../utils/Outils.h"
#include <regex>
#include <vector>

using namespace drogon;
using namespace Outils;

// ------------------------------------------------------------
// Utilitaires propres à ce fichier
// ------------------------------------------------------------

static const std::vector<std::string> TOUS_LES_ROLES = {};

// Texte de la colonne, ou null JSON si la valeur est NULL en base
static Json::Value texteOuNull(const orm::Row &ligne, const char *colonne)
{
    if (ligne[colonne].isNull())
        return Json::Value();
    return Json::Value(ligne[colonne].as<std::string>());
}

// Lit une date envoyée par le navigateur ("2026-12-15T10:00" ou "2026-12-15 10:00:00").
// Retourne 0 si elle est invalide, 1 si elle est vide, 2 si elle est valide.
// sortie = date normalisée "AAAA-MM-JJ HH:MM:SS".
static int lireDate(const std::string &brut, std::string &sortie)
{
    sortie = "";
    if (brut.empty())
        return 1;
    static const std::regex modele(
        "^\\d{4}-(0[1-9]|1[0-2])-(0[1-9]|[12]\\d|3[01])[T ]([01]\\d|2[0-3]):[0-5]\\d(:[0-5]\\d)?$");
    if (!std::regex_match(brut, modele))
        return 0;
    sortie = brut;
    sortie[10] = ' ';
    if (sortie.size() == 16)
        sortie += ":00";
    return 2;
}

// "2026-12-15 10:00:00" -> "15/12/2026 à 10:00"
static std::string dateLisible(const std::string &d)
{
    if (d.size() < 16)
        return d;
    return d.substr(8, 2) + "/" + d.substr(5, 2) + "/" + d.substr(0, 4) + " à " + d.substr(11, 5);
}

static bool estFinal(const std::string &statut)
{
    return statut == "TERMINEE" || statut == "ANNULEE";
}

static bool transitionPermise(const std::string &de, const std::string &vers)
{
    if (de == "PLANIFIEE")
        return vers == "EN_COURS" || vers == "ANNULEE";
    if (de == "EN_COURS")
        return vers == "TERMINEE" || vers == "ANNULEE";
    return false;
}

static std::string libelleStatut(const std::string &statut)
{
    if (statut == "EN_COURS")
        return "en cours";
    if (statut == "TERMINEE")
        return "terminée";
    if (statut == "ANNULEE")
        return "annulée";
    return "planifiée";
}

static std::string lienIntervention(uint64_t entrepriseId, uint64_t interventionId)
{
    return "/entreprise/" + std::to_string(entrepriseId) + "/interventions/" + std::to_string(interventionId);
}

// Le technicien désigné doit être un membre actif de l'entreprise, avec le rôle TECHNICIEN
static void chargerTechnicien(uint64_t entrepriseId,
                              uint64_t membreId,
                              const std::function<void(const HttpResponsePtr &)> &callback,
                              const std::function<void(uint64_t, const std::string &)> &suite)
{
    app().getDbClient()->execSqlAsync(
        "SELECT m.utilisateur_id, u.nom FROM MEMBRE_ENTREPRISE m "
        "JOIN UTILISATEUR u ON u.id = m.utilisateur_id "
        "WHERE m.id = ? AND m.entreprise_id = ? AND m.statut = 'ACTIF' AND m.role = 'TECHNICIEN'",
        [callback, suite](const orm::Result &r)
        {
            if (r.empty())
            {
                Json::Value e(Json::objectValue);
                e["technicien_id"] = "Ce technicien n'est pas disponible dans votre entreprise.";
                callback(erreurValidation(e));
                return;
            }
            suite(r[0]["utilisateur_id"].as<uint64_t>(), r[0]["nom"].as<std::string>());
        },
        [callback](const orm::DrogonDbException &e)
        { erreurServeur(callback, e); },
        membreId, entrepriseId);
}

// Ticket de l'entreprise (404 sinon)
static void chargerTicket(uint64_t entrepriseId,
                          uint64_t ticketId,
                          const std::function<void(const HttpResponsePtr &)> &callback,
                          const std::function<void(const orm::Row &)> &suite)
{
    app().getDbClient()->execSqlAsync(
        "SELECT id, reference, statut, utilisateur_id, membre_assigne_id FROM TICKET "
        "WHERE id = ? AND entreprise_id = ?",
        [callback, suite](const orm::Result &r)
        {
            if (r.empty())
            {
                callback(erreur(k404NotFound, "Ticket introuvable."));
                return;
            }
            suite(r[0]);
        },
        [callback](const orm::DrogonDbException &e)
        { erreurServeur(callback, e); },
        ticketId, entrepriseId);
}

// Intervention de l'entreprise (404 sinon). Un technicien ne retrouve que les siennes.
static void chargerIntervention(uint64_t entrepriseId,
                                uint64_t interventionId,
                                const Membre &acteur,
                                const std::function<void(const HttpResponsePtr &)> &callback,
                                const std::function<void(const orm::Row &)> &suite)
{
    app().getDbClient()->execSqlAsync(
        "SELECT i.id, i.ticket_id, i.technicien_id, i.type, i.statut, i.date_debut, i.date_fin, i.resultat, "
        "       t.reference, t.utilisateur_id AS client_id, mt.utilisateur_id AS technicien_user_id "
        "FROM INTERVENTION i "
        "JOIN TICKET t ON t.id = i.ticket_id "
        "JOIN MEMBRE_ENTREPRISE mt ON mt.id = i.technicien_id "
        "WHERE i.id = ? AND t.entreprise_id = ? AND (? <> 'TECHNICIEN' OR i.technicien_id = ?)",
        [callback, suite](const orm::Result &r)
        {
            if (r.empty())
            {
                callback(erreur(k404NotFound, "Intervention introuvable."));
                return;
            }
            suite(r[0]);
        },
        [callback](const orm::DrogonDbException &e)
        { erreurServeur(callback, e); },
        interventionId, entrepriseId, acteur.role, acteur.id);
}

// ------------------------------------------------------------
// GET /api/v1/entreprises/{id}/interventions
// Admin et agent : toutes ; technicien : seulement les siennes
// ------------------------------------------------------------
void InterventionController::liste(const HttpRequestPtr &req,
                                   std::function<void(const HttpResponsePtr &)> &&callback,
                                   uint64_t entrepriseId)
{
    avecMembre(req, entrepriseId, TOUS_LES_ROLES, callback, [=](const Membre &m)
               { app().getDbClient()->execSqlAsync(
                     "SELECT i.id, i.ticket_id, i.type, i.statut, i.date_debut, i.date_fin, i.technicien_id, "
                     "       ut.nom AS technicien_nom, t.reference, t.titre, c.nom AS client_nom, "
                     "       al.nom_produit AS bien_nom "
                     "FROM INTERVENTION i "
                     "JOIN TICKET t ON t.id = i.ticket_id "
                     "JOIN MEMBRE_ENTREPRISE mt ON mt.id = i.technicien_id "
                     "JOIN UTILISATEUR ut ON ut.id = mt.utilisateur_id "
                     "JOIN UTILISATEUR c ON c.id = t.utilisateur_id "
                     "LEFT JOIN BIEN_CLIENT b ON b.id = t.bien_client_id "
                     "LEFT JOIN ACQUISITION_LIGNE al ON al.id = b.acquisition_ligne_id "
                     "WHERE t.entreprise_id = ? AND (? <> 'TECHNICIEN' OR i.technicien_id = ?) "
                     "ORDER BY (i.date_debut IS NULL), i.date_debut DESC, i.id DESC LIMIT 300",
                     [callback](const orm::Result &r)
                     {
                         Json::Value liste(Json::arrayValue);
                         for (const auto &l : r)
                         {
                             Json::Value i;
                             i["id"] = (Json::UInt64)l["id"].as<uint64_t>();
                             i["ticket_id"] = (Json::UInt64)l["ticket_id"].as<uint64_t>();
                             i["type"] = l["type"].as<std::string>();
                             i["statut"] = l["statut"].as<std::string>();
                             i["date_debut"] = texteOuNull(l, "date_debut");
                             i["date_fin"] = texteOuNull(l, "date_fin");
                             i["technicien_id"] = (Json::UInt64)l["technicien_id"].as<uint64_t>();
                             i["technicien_nom"] = l["technicien_nom"].as<std::string>();
                             i["reference"] = l["reference"].as<std::string>();
                             i["titre"] = l["titre"].as<std::string>();
                             i["client_nom"] = l["client_nom"].as<std::string>();
                             i["bien_nom"] = texteOuNull(l, "bien_nom");
                             liste.append(i);
                         }
                         Json::Value corps;
                         corps["interventions"] = liste;
                         callback(HttpResponse::newHttpJsonResponse(corps));
                     },
                     [callback](const orm::DrogonDbException &e)
                     { erreurServeur(callback, e); },
                     entrepriseId, m.role, m.id); });
}

// ------------------------------------------------------------
// GET /api/v1/entreprises/{id}/interventions/{interventionId}
// ------------------------------------------------------------
void InterventionController::detail(const HttpRequestPtr &req,
                                    std::function<void(const HttpResponsePtr &)> &&callback,
                                    uint64_t entrepriseId,
                                    uint64_t interventionId)
{
    avecMembre(req, entrepriseId, TOUS_LES_ROLES, callback, [=](const Membre &m)
               { app().getDbClient()->execSqlAsync(
                     "SELECT i.id, i.ticket_id, i.technicien_id, i.type, i.diagnostic, i.travaux_effectues, i.resultat, "
                     "       i.date_debut, i.date_fin, i.statut, ut.nom AS technicien_nom, "
                     "       t.reference, t.titre, t.statut AS ticket_statut, "
                     "       c.nom AS client_nom, c.telephone AS client_telephone, c.email AS client_email, "
                     "       al.nom_produit AS bien_nom "
                     "FROM INTERVENTION i "
                     "JOIN TICKET t ON t.id = i.ticket_id "
                     "JOIN MEMBRE_ENTREPRISE mt ON mt.id = i.technicien_id "
                     "JOIN UTILISATEUR ut ON ut.id = mt.utilisateur_id "
                     "JOIN UTILISATEUR c ON c.id = t.utilisateur_id "
                     "LEFT JOIN BIEN_CLIENT b ON b.id = t.bien_client_id "
                     "LEFT JOIN ACQUISITION_LIGNE al ON al.id = b.acquisition_ligne_id "
                     "WHERE i.id = ? AND t.entreprise_id = ? AND (? <> 'TECHNICIEN' OR i.technicien_id = ?)",
                     [callback](const orm::Result &r)
                     {
                         if (r.empty())
                         {
                             callback(erreur(k404NotFound, "Intervention introuvable."));
                             return;
                         }
                         const auto &l = r[0];

                         Json::Value i;
                         i["id"] = (Json::UInt64)l["id"].as<uint64_t>();
                         i["technicien_id"] = (Json::UInt64)l["technicien_id"].as<uint64_t>();
                         i["technicien_nom"] = l["technicien_nom"].as<std::string>();
                         i["type"] = l["type"].as<std::string>();
                         i["statut"] = l["statut"].as<std::string>();
                         i["diagnostic"] = texteOuNull(l, "diagnostic");
                         i["travaux_effectues"] = texteOuNull(l, "travaux_effectues");
                         i["resultat"] = texteOuNull(l, "resultat");
                         i["date_debut"] = texteOuNull(l, "date_debut");
                         i["date_fin"] = texteOuNull(l, "date_fin");

                         Json::Value t;
                         t["id"] = (Json::UInt64)l["ticket_id"].as<uint64_t>();
                         t["reference"] = l["reference"].as<std::string>();
                         t["titre"] = l["titre"].as<std::string>();
                         t["statut"] = l["ticket_statut"].as<std::string>();
                         t["client_nom"] = l["client_nom"].as<std::string>();
                         t["client_telephone"] = texteOuNull(l, "client_telephone");
                         t["client_email"] = l["client_email"].as<std::string>();
                         t["bien_nom"] = texteOuNull(l, "bien_nom");

                         Json::Value corps;
                         corps["intervention"] = i;
                         corps["ticket"] = t;
                         callback(HttpResponse::newHttpJsonResponse(corps));
                     },
                     [callback](const orm::DrogonDbException &e)
                     { erreurServeur(callback, e); },
                     interventionId, entrepriseId, m.role, m.id); });
}

// ------------------------------------------------------------
// POST /api/v1/entreprises/{id}/tickets/{ticketId}/interventions
// Corps : { type, date_debut, technicien_id? }  (technicien_id ignoré pour un technicien)
// ------------------------------------------------------------
void InterventionController::planifier(const HttpRequestPtr &req,
                                       std::function<void(const HttpResponsePtr &)> &&callback,
                                       uint64_t entrepriseId,
                                       uint64_t ticketId)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    uint64_t uid = idUtilisateur(req);
    std::string type = texte(*json, "type");
    std::string debut;
    int etatDate = lireDate(texte(*json, "date_debut"), debut);
    uint64_t technicienDemande = entier(*json, "technicien_id");

    Json::Value erreurs(Json::objectValue);
    if (type.empty())
        erreurs["type"] = "Choisissez un type d'intervention.";
    else if (type.size() > 60)
        erreurs["type"] = "Le type est trop long.";
    if (etatDate != 2)
        erreurs["date_debut"] = "Choisissez une date et une heure valides.";
    if (!erreurs.empty())
    {
        callback(erreurValidation(erreurs));
        return;
    }

    avecMembre(req, entrepriseId, TOUS_LES_ROLES, callback, [=](const Membre &acteur)
               {
        // Un technicien planifie pour lui-même ; l'agent et l'administrateur désignent le technicien
        uint64_t technicienId = (acteur.role == "TECHNICIEN") ? acteur.id : technicienDemande;
        if (technicienId == 0)
        {
            Json::Value e(Json::objectValue);
            e["technicien_id"] = "Choisissez un technicien.";
            callback(erreurValidation(e));
            return;
        }

        chargerTicket(entrepriseId, ticketId, callback, [=](const orm::Row &t) {
            std::string statutTicket = t["statut"].as<std::string>();
            std::string reference = t["reference"].as<std::string>();
            uint64_t clientId = t["utilisateur_id"].as<uint64_t>();
            uint64_t assigne = t["membre_assigne_id"].isNull() ? 0 : t["membre_assigne_id"].as<uint64_t>();

            if (statutTicket != "OUVERT" && statutTicket != "EN_COURS" && statutTicket != "EN_ATTENTE_CLIENT")
            {
                callback(erreur(k409Conflict,
                                "Ce ticket est résolu ou clôturé : rouvrez-le avant de planifier une intervention."));
                return;
            }
            if (acteur.role == "TECHNICIEN" && assigne != acteur.id)
            {
                callback(erreur(k403Forbidden, "Ce ticket ne vous est pas affecté."));
                return;
            }

            chargerTechnicien(entrepriseId, technicienId, callback, [=](uint64_t techUserId, const std::string &techNom) {
                std::string nouveauStatutTicket = (statutTicket == "OUVERT") ? "EN_COURS" : statutTicket;

                app().getDbClient()->newTransactionAsync([=](const std::shared_ptr<orm::Transaction> &trans) {
                    if (!trans)
                    {
                        callback(erreur(k500InternalServerError, "Erreur serveur."));
                        return;
                    }
                    auto erreurTx = [trans, callback](const orm::DrogonDbException &e) {
                        trans->rollback();
                        erreurServeur(callback, e);
                    };

                    trans->execSqlAsync(
                        "INSERT INTO INTERVENTION (ticket_id, technicien_id, type, date_debut, statut) "
                        "VALUES (?, ?, ?, ?, 'PLANIFIEE')",
                        [=](const orm::Result &res) {
                            uint64_t interventionId = res.insertId();

                            // Dernière étape : audit, notifications et réponse
                            auto finir = [=]() {
                                Json::Value valeur;
                                valeur["ticket"] = reference;
                                valeur["type"] = type;
                                valeur["date_debut"] = debut;
                                valeur["technicien_id"] = (Json::UInt64)technicienId;
                                audit(req, uid, entrepriseId, "INTERVENTION_CREEE", "INTERVENTION", interventionId, valeur);

                                if (clientId != uid)
                                    notifier(clientId,
                                             "Intervention planifiée",
                                             "Une intervention (" + type + ") est prévue le " + dateLisible(debut) +
                                                 " pour votre ticket " + reference + ".",
                                             "INTERVENTION",
                                             "/mes-tickets/" + std::to_string(ticketId));
                                if (techUserId != uid)
                                    notifierEntreprise(techUserId, entrepriseId,
                                             "Intervention à réaliser",
                                             reference + " : " + type + " le " + dateLisible(debut) + ".",
                                             "INTERVENTION",
                                             lienIntervention(entrepriseId, interventionId));
                                if (acteur.role == "TECHNICIEN")
                                    notifierEquipe(entrepriseId,
                                                   uid,
                                                   "Intervention planifiée sur " + reference,
                                                   techNom + " a planifié : " + type + " le " + dateLisible(debut) + ".",
                                                   "INTERVENTION",
                                                   lienIntervention(entrepriseId, interventionId));

                                Json::Value corps;
                                corps["message"] = "Intervention planifiée.";
                                corps["id"] = (Json::UInt64)interventionId;
                                auto resp = HttpResponse::newHttpJsonResponse(corps);
                                resp->setStatusCode(k201Created);
                                callback(resp);
                            };

                            // Historique du ticket
                            auto historique = [=]() {
                                trans->execSqlAsync(
                                    "INSERT INTO HISTORIQUE_TICKET (ticket_id, utilisateur_id, action, "
                                    "ancien_statut, nouveau_statut, commentaire) "
                                    "VALUES (?, ?, 'INTERVENTION_PLANIFIEE', NULL, NULL, ?)",
                                    [=](const orm::Result &) { finir(); },
                                    erreurTx,
                                    ticketId, uid,
                                    "Intervention « " + type + " » planifiée le " + dateLisible(debut) + " (" + techNom + ")");
                            };

                            if (assigne != 0)
                            {
                                historique();
                                return;
                            }

                            // Ticket non affecté : il est confié au technicien désigné
                            trans->execSqlAsync(
                                "UPDATE TICKET SET membre_assigne_id = ?, "
                                "statut = CASE WHEN statut = 'OUVERT' THEN 'EN_COURS' ELSE statut END "
                                "WHERE id = ? AND entreprise_id = ? AND membre_assigne_id IS NULL",
                                [=](const orm::Result &) {
                                    trans->execSqlAsync(
                                        "INSERT INTO HISTORIQUE_TICKET (ticket_id, utilisateur_id, action, "
                                        "ancien_statut, nouveau_statut, commentaire) "
                                        "VALUES (?, ?, 'AFFECTATION', ?, ?, ?)",
                                        [=](const orm::Result &) { historique(); },
                                        erreurTx,
                                        ticketId, uid, statutTicket, nouveauStatutTicket, "Affecté à " + techNom);
                                },
                                erreurTx,
                                technicienId, ticketId, entrepriseId);
                        },
                        erreurTx,
                        ticketId, technicienId, type, debut);
                });
            });
        }); });
}

// ------------------------------------------------------------
// POST /api/v1/entreprises/{id}/interventions/{interventionId}/modifier
// Corps : { type, date_debut, date_fin?, diagnostic?, travaux_effectues?, resultat?, technicien_id? }
// ------------------------------------------------------------
void InterventionController::modifier(const HttpRequestPtr &req,
                                      std::function<void(const HttpResponsePtr &)> &&callback,
                                      uint64_t entrepriseId,
                                      uint64_t interventionId)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    uint64_t uid = idUtilisateur(req);
    std::string type = texte(*json, "type");
    std::string debut, fin;
    int etatDebut = lireDate(texte(*json, "date_debut"), debut);
    int etatFin = lireDate(texte(*json, "date_fin"), fin);
    std::string diagnostic = texte(*json, "diagnostic");
    std::string travaux = texte(*json, "travaux_effectues");
    std::string resultat = texte(*json, "resultat");
    uint64_t technicienDemande = entier(*json, "technicien_id");

    Json::Value erreurs(Json::objectValue);
    if (type.empty())
        erreurs["type"] = "Choisissez un type d'intervention.";
    else if (type.size() > 60)
        erreurs["type"] = "Le type est trop long.";
    if (etatDebut != 2)
        erreurs["date_debut"] = "Choisissez une date et une heure valides.";
    if (etatFin == 0)
        erreurs["date_fin"] = "Date de fin invalide.";
    else if (etatFin == 2 && etatDebut == 2 && fin < debut)
        erreurs["date_fin"] = "La fin ne peut pas précéder le début.";
    if (diagnostic.size() > 5000)
        erreurs["diagnostic"] = "Le diagnostic est trop long.";
    if (travaux.size() > 5000)
        erreurs["travaux_effectues"] = "Le texte est trop long.";
    if (resultat.size() > 5000)
        erreurs["resultat"] = "Le résultat est trop long.";
    if (!erreurs.empty())
    {
        callback(erreurValidation(erreurs));
        return;
    }

    avecMembre(req, entrepriseId, TOUS_LES_ROLES, callback, [=](const Membre &acteur)
               { chargerIntervention(entrepriseId, interventionId, acteur, callback, [=](const orm::Row &r)
                                     {
            std::string statut = r["statut"].as<std::string>();
            uint64_t ticketId = r["ticket_id"].as<uint64_t>();
            uint64_t ancienTech = r["technicien_id"].as<uint64_t>();
            uint64_t ancienTechUser = r["technicien_user_id"].as<uint64_t>();
            std::string ancienDebut = r["date_debut"].isNull() ? "" : r["date_debut"].as<std::string>();
            std::string reference = r["reference"].as<std::string>();
            uint64_t clientId = r["client_id"].as<uint64_t>();

            if (estFinal(statut))
            {
                callback(erreur(k409Conflict, "Cette intervention est terminée ou annulée : elle n'est plus modifiable."));
                return;
            }

            // Seuls l'agent et l'administrateur peuvent réassigner
            uint64_t cibleId = ancienTech;
            if (acteur.role != "TECHNICIEN" && technicienDemande != 0)
                cibleId = technicienDemande;
            bool reassigne = (cibleId != ancienTech);
            bool replanifie = (debut != ancienDebut);

            auto appliquer = [=](uint64_t cibleUserId, const std::string &cibleNom) {
                app().getDbClient()->newTransactionAsync([=](const std::shared_ptr<orm::Transaction> &trans) {
                    if (!trans)
                    {
                        callback(erreur(k500InternalServerError, "Erreur serveur."));
                        return;
                    }
                    auto erreurTx = [trans, callback](const orm::DrogonDbException &e) {
                        trans->rollback();
                        erreurServeur(callback, e);
                    };

                    auto finir = [=]() {
                        Json::Value valeur;
                        valeur["ticket"] = reference;
                        valeur["type"] = type;
                        valeur["date_debut"] = debut;
                        valeur["date_fin"] = fin;
                        valeur["technicien_id"] = (Json::UInt64)cibleId;
                        valeur["replanifie"] = replanifie;
                        valeur["reassigne"] = reassigne;
                        audit(req, uid, entrepriseId, "INTERVENTION_MODIFIEE", "INTERVENTION", interventionId, valeur);

                        if (replanifie && clientId != uid)
                            notifier(clientId,
                                     "Intervention replanifiée",
                                     "Votre intervention (" + type + ") est maintenant prévue le " + dateLisible(debut) +
                                         " (ticket " + reference + ").",
                                     "INTERVENTION",
                                     "/mes-tickets/" + std::to_string(ticketId));

                        if (reassigne)
                        {
                            if (cibleUserId != uid)
                                notifierEntreprise(cibleUserId, entrepriseId,
                                         "Intervention à réaliser",
                                         reference + " : " + type + " le " + dateLisible(debut) + ".",
                                         "INTERVENTION",
                                         lienIntervention(entrepriseId, interventionId));
                            if (ancienTechUser != uid)
                                notifierEntreprise(ancienTechUser, entrepriseId,
                                         "Intervention retirée",
                                         "L'intervention « " + type + " » du ticket " + reference +
                                             " a été confiée à " + cibleNom + ".",
                                         "INTERVENTION");
                        }
                        else if (replanifie && ancienTechUser != uid)
                        {
                            notifier(ancienTechUser,
                                     "Intervention replanifiée",
                                     reference + " : " + type + " le " + dateLisible(debut) + ".",
                                     "INTERVENTION",
                                     lienIntervention(entrepriseId, interventionId));
                        }

                        Json::Value corps;
                        corps["message"] = "Intervention mise à jour.";
                        callback(HttpResponse::newHttpJsonResponse(corps));
                    };

                    // Pas de contrôle du nombre de lignes modifiées : MySQL ne compte pas les lignes inchangées
                    trans->execSqlAsync(
                        "UPDATE INTERVENTION SET type = ?, date_debut = ?, date_fin = NULLIF(?, ''), "
                        "diagnostic = NULLIF(?, ''), travaux_effectues = NULLIF(?, ''), resultat = NULLIF(?, ''), "
                        "technicien_id = ? WHERE id = ? AND statut NOT IN ('TERMINEE', 'ANNULEE')",
                        [=](const orm::Result &) {
                            // L'historique du ticket ne garde que les changements significatifs
                            if (!replanifie && !reassigne)
                            {
                                finir();
                                return;
                            }
                            std::string commentaire = reassigne
                                                          ? "Intervention « " + type + " » confiée à " + cibleNom
                                                          : "Intervention « " + type + " » replanifiée le " + dateLisible(debut);
                            if (reassigne && replanifie)
                                commentaire += " (prévue le " + dateLisible(debut) + ")";

                            trans->execSqlAsync(
                                "INSERT INTO HISTORIQUE_TICKET (ticket_id, utilisateur_id, action, "
                                "ancien_statut, nouveau_statut, commentaire) "
                                "VALUES (?, ?, 'INTERVENTION_MODIFIEE', NULL, NULL, ?)",
                                [=](const orm::Result &) { finir(); },
                                erreurTx,
                                ticketId, uid, commentaire);
                        },
                        erreurTx,
                        type, debut, fin, diagnostic, travaux, resultat, cibleId, interventionId);
                });
            };

            if (reassigne)
                chargerTechnicien(entrepriseId, cibleId, callback, appliquer);
            else
                appliquer(ancienTechUser, ""); }); });
}

// ------------------------------------------------------------
// POST /api/v1/entreprises/{id}/interventions/{interventionId}/statut
// Corps : { statut }  (EN_COURS, TERMINEE ou ANNULEE)
// ------------------------------------------------------------
void InterventionController::changerStatut(const HttpRequestPtr &req,
                                           std::function<void(const HttpResponsePtr &)> &&callback,
                                           uint64_t entrepriseId,
                                           uint64_t interventionId)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    uint64_t uid = idUtilisateur(req);
    std::string nouveau = texte(*json, "statut");
    if (nouveau != "EN_COURS" && nouveau != "TERMINEE" && nouveau != "ANNULEE")
    {
        Json::Value e(Json::objectValue);
        e["statut"] = "Statut invalide.";
        callback(erreurValidation(e));
        return;
    }

    avecMembre(req, entrepriseId, TOUS_LES_ROLES, callback, [=](const Membre &acteur)
               { chargerIntervention(entrepriseId, interventionId, acteur, callback, [=](const orm::Row &r)
                                     {
            std::string ancien = r["statut"].as<std::string>();
            std::string type = r["type"].as<std::string>();
            std::string reference = r["reference"].as<std::string>();
            uint64_t ticketId = r["ticket_id"].as<uint64_t>();
            uint64_t clientId = r["client_id"].as<uint64_t>();
            uint64_t techUserId = r["technicien_user_id"].as<uint64_t>();
            bool resultatRenseigne = !r["resultat"].isNull() && !r["resultat"].as<std::string>().empty();

            if (!transitionPermise(ancien, nouveau))
            {
                callback(erreur(k409Conflict, "Ce changement de statut n'est pas autorisé."));
                return;
            }
            if (nouveau == "TERMINEE" && !resultatRenseigne)
            {
                Json::Value e(Json::objectValue);
                e["resultat"] = "Renseignez le résultat avant de terminer l'intervention.";
                callback(erreurValidation(e));
                return;
            }

            app().getDbClient()->newTransactionAsync([=](const std::shared_ptr<orm::Transaction> &trans) {
                if (!trans)
                {
                    callback(erreur(k500InternalServerError, "Erreur serveur."));
                    return;
                }
                auto erreurTx = [trans, callback](const orm::DrogonDbException &e) {
                    trans->rollback();
                    erreurServeur(callback, e);
                };

                // Au démarrage, la date de début est posée si elle manque ; à la fin, la date de fin aussi
                trans->execSqlAsync(
                    "UPDATE INTERVENTION SET statut = ?, "
                    "date_debut = CASE WHEN ? = 'EN_COURS' AND date_debut IS NULL THEN NOW() ELSE date_debut END, "
                    "date_fin = CASE WHEN ? = 'TERMINEE' THEN COALESCE(date_fin, NOW()) ELSE date_fin END "
                    "WHERE id = ? AND statut = ?",
                    [=](const orm::Result &res) {
                        if (res.affectedRows() == 0)
                        {
                            trans->rollback();
                            callback(erreur(k409Conflict, "L'intervention a changé entre-temps : rechargez la page."));
                            return;
                        }

                        trans->execSqlAsync(
                            "INSERT INTO HISTORIQUE_TICKET (ticket_id, utilisateur_id, action, "
                            "ancien_statut, nouveau_statut, commentaire) "
                            "VALUES (?, ?, 'INTERVENTION_STATUT', NULL, NULL, ?)",
                            [=](const orm::Result &) {
                                Json::Value valeur;
                                valeur["ticket"] = reference;
                                valeur["type"] = type;
                                valeur["ancien_statut"] = ancien;
                                valeur["nouveau_statut"] = nouveau;
                                audit(req, uid, entrepriseId, "INTERVENTION_STATUT", "INTERVENTION", interventionId, valeur);

                                std::string lien = lienIntervention(entrepriseId, interventionId);
                                std::string lienClient = "/mes-tickets/" + std::to_string(ticketId);

                                if (nouveau == "TERMINEE")
                                {
                                    if (clientId != uid)
                                        notifierEntreprise(clientId, entrepriseId,
                                                 "Intervention terminée",
                                                 "L'intervention (" + type + ") sur votre ticket " + reference + " est terminée.",
                                                 "INTERVENTION",
                                                 lienClient);
                                    notifierEquipe(entrepriseId,
                                                   uid,
                                                   "Intervention terminée sur " + reference,
                                                   type + " : l'intervention est terminée.",
                                                   "INTERVENTION",
                                                   lien);
                                }
                                else if (nouveau == "ANNULEE")
                                {
                                    if (clientId != uid)
                                        notifier(clientId,
                                                 "Intervention annulée",
                                                 "L'intervention (" + type + ") prévue sur votre ticket " + reference +
                                                     " est annulée.",
                                                 "INTERVENTION",
                                                 lienClient);
                                    if (techUserId != uid)
                                        notifier(techUserId,
                                                 "Intervention annulée",
                                                 reference + " : " + type + " est annulée.",
                                                 "INTERVENTION",
                                                 lien);
                                    notifierEquipe(entrepriseId,
                                                   uid,
                                                   "Intervention annulée sur " + reference,
                                                   type + " : l'intervention est annulée.",
                                                   "INTERVENTION",
                                                   lien);
                                }

                                Json::Value corps;
                                corps["message"] = "Intervention " + libelleStatut(nouveau) + ".";
                                callback(HttpResponse::newHttpJsonResponse(corps));
                            },
                            erreurTx,
                            ticketId, uid, "Intervention « " + type + " » " + libelleStatut(nouveau));
                    },
                    erreurTx,
                    nouveau, nouveau, nouveau, interventionId, ancien);
            }); }); });
}